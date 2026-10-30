#pragma once

#include "research_learned_membership.h"
#include <random>
#include <set>

namespace learned_membership_tests {

inline void Check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(std::string("learned self-test: ") + reason);
}
template<class Exception, class Function>
inline void Throws(Function function, const char* reason) {
    try { function(); }
    catch (const Exception&) { return; }
    throw std::runtime_error(std::string("learned self-test: ") + reason);
}
inline std::string Number(uint64_t value) {
    std::string result(8, '\0');
    for (unsigned i = 0; i < 8; ++i) result[7 - i] = static_cast<char>(value >> (8 * i));
    return result;
}
inline std::vector<std::string> Sorted(std::vector<std::string> keys) {
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}
inline void Boundaries(unsigned degree, bool model_only) {
    std::vector<std::string> keys{
        "", std::string(1, '\0'), std::string(2, '\0'), std::string("\0\xff", 2),
        "a", "aa", std::string("aa\0", 3), std::string("aa\xff", 3),
        std::string(1, '\xff'), std::string("\xff\0z", 3),
        std::string(4095, '\0'), std::string(4096, '\0'), std::string(4096, 'x')};
    auto near = keys.back();
    near.back() = 'y';
    keys.push_back(near);
    keys = Sorted(std::move(keys));
    exactkeys::LearnedKeyModel decoder(keys, 3, 4096, degree, model_only);
    exactkeys::LearnedMembership membership(keys, 3, 4096, degree, model_only, 0);
    std::string reconstructed;
    reconstructed.reserve(4096);
    size_t valid = 0;
    for (size_t i = 0; i < keys.size(); ++i) {
        const bool accepted = decoder.reconstruct(i, reconstructed);
        Check(accepted == decoder.valid(i), "decoder validity mismatch");
        Check(!accepted || reconstructed == keys[i], "reconstruction changes bytes or length");
        Check(model_only || accepted, "lossless decoder omitted a coordinate");
        Check(membership.contains(keys[i], 0) == accepted, "inverse fallback lost a certified member");
        valid += accepted;
    }
    Check(valid == decoder.valid_entries(), "decoder valid count differs");
    Check(membership.valid_entries() == valid, "wrapper valid count differs");
    const std::set<std::string> oracle(keys.begin(), keys.end());
    auto reject_if_nonmember = [&](const std::string& query) {
        if (!oracle.count(query)) Check(!membership.contains(query, 0), "adversarial false positive");
    };
    for (const auto& key : keys) {
        if (!key.empty()) {
            auto changed = key;
            changed.back() ^= 1;
            reject_if_nonmember(changed);
            reject_if_nonmember(key.substr(0, key.size() - 1));
            changed = key;
            changed.front() ^= static_cast<char>(0x80);
            reject_if_nonmember(changed);
        }
        if (key.size() < 4096) reject_if_nonmember(key + std::string(1, '\0'));
    }
    std::mt19937_64 random(7091 + degree);
    for (unsigned trial = 0; trial < 128; ++trial) {
        std::string query(random() % 80, '\0');
        for (auto& byte : query) byte = static_cast<char>(random());
        reject_if_nonmember(query);
    }
    Check(!membership.contains(std::string(4097, 'x'), 0), "oversize lookup accepted");
    const auto memory = membership.memory();
    Throws<std::invalid_argument>([&] { membership.set(std::string(4097, 'x'), true, 100); },
                                  "oversize mutation accepted");
    membership.set("new", true, 1); // Rejection must not advance the sequence.
    Check(memory.requested == membership.memory().requested, "insertion retained a key overlay");
    Check(!membership.contains("new", 1), "insertion certified before rebuild");
    Check(membership.memory().usable >= membership.memory().requested, "invalid usable accounting");
    if (model_only) {
        Check(!membership.residual_payload_bytes() && !membership.raw_payload_bytes(),
              "model-only mode retained identity residuals");
    }
}

inline void TrainedQuadraticAndRouting() {
    std::vector<std::string> quadratic;
    for (uint64_t i = 0; i < 256; ++i) quadratic.push_back(Number(i * i));
    exactkeys::LearnedMembership constant(quadratic, 64, 4096, 0, true, 0);
    exactkeys::LearnedMembership cubic(quadratic, 64, 4096, 3, true, 0);
    Check(cubic.valid_entries() * 10 > quadratic.size() * 9,
          "cubic training did not certify over 90 percent of quadratic keys");
    Check(constant.valid_entries() < cubic.valid_entries(),
          "trained cubic model did not improve on constant ablation");
    size_t accepted = 0;
    for (const auto& key : quadratic) accepted += cubic.contains(key, 0);
    Check(accepted == cubic.valid_entries(), "inverse lost valid quadratic outputs");
    Check(cubic.model_parameter_bytes() != 0, "trained model has no parameters");
    Check(!cubic.raw_payload_bytes() && !cubic.residual_payload_bytes(),
          "quadratic model-only proof retained exact payloads");

    // All but the last key share the same first eight variable bytes. Their
    // inverse feature is identical, so radius zero cannot route them all.
    // The forward model still certifies them, and exact fallback must recover.
    std::vector<std::string> collisions;
    for (unsigned i = 0; i < 64; ++i)
        collisions.push_back(std::string(8, '\0') + std::string(1, static_cast<char>(i)));
    collisions.emplace_back(1, '\1');
    exactkeys::LearnedMembership routed(collisions, 8, 4096, 1, true, 0);
    Check(routed.valid_entries() == collisions.size(), "linear fixture failed certification");
    for (const auto& key : collisions) Check(routed.contains(key, 0), "inverse collision lost member");
    Check(routed.stats().search_fallbacks >= 60, "inverse was not tested on colliding features");
    Check(routed.stats().fallback_decodes != 0, "certified fallback was not exercised");

    // An odd constant-fit block certifies its middle linear sample. This gives
    // sparse valid words and exercises rank/select across zero and nonzero bits.
    std::vector<std::string> linear;
    for (uint64_t i = 0; i < 257; ++i) linear.push_back(Number(i * 3));
    exactkeys::LearnedKeyModel sparse_decoder(linear, 17, 4096, 0, true);
    exactkeys::LearnedMembership sparse(linear, 17, 4096, 0, true, 0);
    Check(sparse.valid_entries() && sparse.valid_entries() < linear.size(),
          "sparse-certificate fixture is not partial");
    for (size_t i = 0; i < linear.size(); ++i) {
        Check(sparse.contains(linear[i], 0) == sparse_decoder.valid(i),
              "sparse rank/select membership mismatch");
        Check(!sparse.contains(Number(i * 3 + 1), 0), "sparse certificate false positive");
    }
}

inline void MutationAndEmpty(unsigned degree, bool model_only, bool plain = false) {
    exactkeys::LearnedMembership empty({}, 1, 4096, degree, model_only, 0, 0, plain);
    Check(!empty.contains("", 0) && !empty.current("absent"), "empty certificate accepts key");
    empty.set("", true, 1);
    Check(!empty.current(""), "empty insertion accepted without recertification");
    empty.rebuild({""}, 1);
    Check(empty.current("") && !empty.contains("", 0), "empty singleton source floor");
    empty.set("", false, 2);
    empty.set("", true, 3);
    Check(!empty.current(""), "reinsertion cleared revocation");
    empty.rebuild({""}, 3);
    Check(empty.current(""), "empty singleton recertification failed");
    empty.rebuild({}, 3);
    Check(!empty.current(""), "rebuild retained an old singleton");

    exactkeys::LearnedMembership membership({"a", "b"}, 1, 4096, degree, model_only, 0, 0, plain);
    membership.set("a", false, 1);
    Check(!membership.current("a") && membership.revoked_entries() == 1, "delete was not revoked");
    membership.set("a", false, 1);
    Check(membership.revoked_entries() == 1, "repeated deletion counted twice");
    membership.set("a", true, 2);
    const std::string fresh("new\0key", 7);
    membership.set(fresh, true, 3);
    Check(!membership.current("a") && !membership.current(fresh), "new identity accepted before rebuild");
    auto current = Sorted({"a", "b", fresh});
    membership.rebuild(current, 3);
    for (const auto& key : current) {
        Check(membership.current(key), "recertification failed current member");
        Check(!membership.contains(key, 2), "new generation accepted an old snapshot");
    }
    membership.set("b", false, 4);
    Throws<std::invalid_argument>([&] { membership.rebuild(current, 3); }, "stale rebuild was accepted");
    Check(!membership.current("b") && membership.source_seq() == 3,
          "rejected rebuild changed revocations or source");
    Throws<std::invalid_argument>([&] { membership.set("b", true, 2); }, "nonmonotone update accepted");
    current = Sorted({"a", fresh});
    membership.rebuild(current, 4);
    Check(!membership.current("b") && membership.current("a"), "recertified deletion differs");
    Check(membership.last_rebuild_peak().requested >= membership.memory().requested,
          "rebuild peak excludes current ownership");
}

inline void RandomHistories(unsigned degree, bool model_only) {
    std::vector<std::string> universe;
    for (unsigned i = 0; i < 50; ++i)
        universe.push_back(std::string("bin\0", 4) + std::string(1, static_cast<char>(i)) +
                           std::string(i % 11, '\xff'));
    auto initial = Sorted(std::vector<std::string>(universe.begin(), universe.begin() + 25));
    exactkeys::LearnedMembership membership(initial, 7, 64, degree, model_only, 1);
    std::set<std::string> state(initial.begin(), initial.end());
    std::vector<std::set<std::string>> history{state};
    std::mt19937_64 random(831019 + degree);
    for (uint64_t sequence = 1; sequence <= 120; ++sequence) {
        const auto& key = universe[random() % universe.size()];
        const bool present = random() & 1;
        membership.set(key, present, sequence);
        if (present) state.insert(key); else state.erase(key);
        history.push_back(state);
        if (sequence % 13 == 0) {
            const std::vector<std::string> now(state.begin(), state.end());
            membership.rebuild(now, sequence);
            if (!model_only)
                for (const auto& member : state) Check(membership.current(member), "lossless rebuild omitted member");
        }
        for (const auto& query : universe) {
            for (uint64_t snapshot : {uint64_t{0}, sequence / 2, sequence - 1, sequence}) {
                if (membership.contains(query, snapshot)) {
                    Check(snapshot >= membership.source_seq(), "historical source floor ignored");
                    Check(history[snapshot].count(query), "historical false positive");
                }
            }
        }
        Check(membership.certified_entries() <= state.size(), "certified population exceeds live set");
    }
}

} // namespace learned_membership_tests

inline void RunLearnedSelfTests() {
    using namespace learned_membership_tests;
    for (unsigned degree : {0U, 1U, 3U}) {
        for (bool model_only : {false, true}) {
            Boundaries(degree, model_only);
            MutationAndEmpty(degree, model_only);
            RandomHistories(degree, model_only);
        }
    }
    MutationAndEmpty(1, false, true);
    TrainedQuadraticAndRouting();
}
