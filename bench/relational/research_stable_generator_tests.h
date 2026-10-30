#pragma once

#include "research_stable_generator_membership.h"
#include <algorithm>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace stable_generator_tests {

inline void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string("stable generator self-test: ") + message);
}
template<class Function>
inline void Invalid(Function function, const char* message) {
    try { function(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error(std::string("stable generator self-test: ") + message);
}
inline std::string Number(uint64_t number) {
    std::string bytes(8, '\0');
    for (unsigned i = 0; i < 8; ++i) bytes[7-i] = static_cast<char>(number >> (8*i));
    return bytes;
}
inline std::string Square(uint64_t coordinate) { return Number(coordinate * coordinate); }
inline std::vector<std::string> Quadratic() {
    std::vector<std::string> keys;
    for (uint64_t i = 0; i < 128; ++i) keys.push_back(Square(i));
    return keys;
}
inline std::vector<std::string> Sorted(std::vector<std::string> keys) {
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}
constexpr size_t kBudget = 1U << 20;
using exactkeys::StableGeneratorMembership;

inline void ExtrapolationAndRevocation() {
    const auto initial = Quadratic();
    StableGeneratorMembership model(initial, 16, 4096, 3, 2, kBudget);
    size_t initial_accepted = 0;
    for (const auto& key : initial) initial_accepted += model.current(key);
    Check(initial_accepted * 10 > initial.size() * 9, "quadratic initial coverage below90 percent");
    Check(initial_accepted == model.certified_entries(), "initial canonical count mismatch");
    Check(model.model_count() > 0, "quadratic model was not admitted");
    Check(model.memory().requested <= kBudget, "initial owned budget exceeded");
    Check(model.construction_peak().requested >= model.memory().requested, "construction peak excludes resident model");
    for (uint64_t i = 128; i < 256; ++i)
        Check(!model.current(Square(i)), "never-inserted generated key accepted");

    std::vector<std::string> admitted;
    uint64_t sequence = 0;
    const auto admitted_before = model.admitted_insertions();
    for (uint64_t i = 128; i < 256; ++i) {
        const auto key = Square(i);
        model.set(key, true, ++sequence);
        if (model.current(key)) {
            admitted.push_back(key);
            Check(!model.contains(key, sequence-1), "insertion certified a pre-birth snapshot");
        }
        Check(model.memory().requested <= kBudget, "insertion grew beyond owned budget");
    }
    Check(admitted.size() * 10 > 128 * 9, "quadratic unseen-key admission below90 percent");
    Check(model.admitted_insertions() - admitted_before >= admitted.size(), "admitted insertion counter omitted accepted keys");
    Check(model.certified_entries() == initial_accepted + admitted.size(), "insertion canonical count mismatch");

    // Deletion must remove every possible proof; reinsertion reuses the stable
    // identity but must not revive a proof at a snapshot inside its absence.
    for (const auto& key : admitted) {
        model.set(key, false, ++sequence);
        const uint64_t deleted_at = sequence;
        Check(!model.current(key), "deleted generated key remains occupied");
        model.set(key, true, ++sequence);
        Check(model.current(key), "same-coordinate reinsertion failed");
        Check(!model.contains(key, deleted_at), "reinsertion certified deleted snapshot");
    }
    Check(model.certified_entries() == initial_accepted + admitted.size(), "reinsertion duplicated certificate count");
    for (uint64_t i = 0; i < 256; ++i) model.set(Square(i), false, ++sequence);
    Check(model.certified_entries() == 0, "delete-all left occupied aliases");
    for (uint64_t i = 0; i < 256; ++i)
        Check(!model.current(Square(i)), "delete-all left a positive proof");
}

inline void SnapshotFloorsAndValidation() {
    const auto keys = Quadratic();
    StableGeneratorMembership model(keys, 16, 4096, 3, 2, kBudget, 50);
    for (const auto& key : keys) Check(!model.contains(key, 49), "initial source floor ignored");
    const auto bytes_before = model.memory().requested;
    const auto certified_before = model.certified_entries();
    Invalid([&] { model.set(std::string(4097, 'x'), true, 1000); }, "oversized insertion accepted");
    Invalid([&] { model.set(keys.front(), false, 49); }, "stale sequence accepted");
    Check(model.memory().requested == bytes_before && model.certified_entries() == certified_before,
          "rejected mutation changed resident certificate");
    // Rejected future sequence must not prevent a valid next commit.
    model.set(Square(128), true, 51);
    model.set(Square(128), true, 51); // Same-commit/no-op update is permitted.
    Check(!model.contains(Square(128), 50), "word activation floor permits a pre-insertion proof");
    Check(!model.current(std::string(4097, 'x')), "oversized query accepted");
    Invalid([&] { StableGeneratorMembership bad({"a", "a"}, 16, 4096, 3, 2, kBudget); },
            "duplicate initial source accepted");
    Invalid([&] { StableGeneratorMembership bad({"b", "a"}, 16, 4096, 3, 2, kBudget); },
            "unsorted initial source accepted");
    Invalid([&] { StableGeneratorMembership bad({std::string(4097, 'x')}, 16, 4096, 3, 2, kBudget); },
            "oversized initial key accepted");
}

inline void BoundedStorageAndPrefixCrossing() {
    const auto keys = Quadratic();
    StableGeneratorMembership model(keys, 16, 4096, 3, 2, kBudget);
    const auto before = model.memory().requested;
    uint64_t sequence = 0;
    // 0..127 squared shares six leading zero bytes.65536 crosses that literal
    // prefix; it cannot become a proof merely by extending occupancy.
    for (const auto& key : {Square(256), Number(UINT64_MAX), Number(uint64_t{1} << 48)}) {
        model.set(key, true, ++sequence);
        Check(!model.current(key), "out-of-context key gained a false extrapolation proof");
        Check(model.memory().requested == before, "far coordinate allocated new storage");
    }
    const size_t tight_budget = before;
    StableGeneratorMembership tight(keys, 16, 4096, 3, 2, tight_budget);
    for (uint64_t i = 128; i < 256; ++i) {
        tight.set(Square(i), true, i);
        Check(tight.memory().requested <= tight_budget, "occupancy growth exceeds tight budget");
    }
    Invalid([&] { StableGeneratorMembership zero(keys, 16, 4096, 3, 2, 0); },
            "zero budget below object size accepted");
    StableGeneratorMembership shell({}, 16, 4096, 3, 2, sizeof(StableGeneratorMembership));
    Check(shell.memory().requested <= sizeof(StableGeneratorMembership), "empty shell exceeds minimal budget");
    shell.set(Square(1), true, 1);
    Check(!shell.current(Square(1)), "empty model fabricated an inserted-key generator");
}

inline void ArbitraryBytesAndCanonicalAliases() {
    auto keys = Sorted({"", std::string(1, '\0'), std::string(2, '\0'),
                        std::string("\0\xff", 2), "a", "aa", std::string("a\0", 2),
                        std::string(1, '\xff'), std::string("\xff\0", 2),
                        std::string(4096, '\0'), std::string(4096, '\xff')});
    StableGeneratorMembership model(keys, 16, 4096, 3, 2, kBudget);
    std::set<std::string> live(keys.begin(), keys.end());
    auto verify_absent = [&](const std::string& key) {
        if (!live.count(key)) Check(!model.current(key), "arbitrary-byte nonmember accepted");
    };
    for (const auto& key : keys) {
        auto changed = key;
        if (changed.empty()) changed = "missing";
        else changed.back() ^= 1;
        verify_absent(changed);
        if (!key.empty()) verify_absent(key.substr(0, key.size()-1));
        if (key.size() < 4096) verify_absent(key + std::string(1, '\0'));
    }
    uint64_t sequence = 0;
    for (const auto& key : keys) {
        model.set(key, false, ++sequence);
        live.erase(key);
        Check(!model.current(key), "binary-key deletion left a proof");
    }

    // Both strings share the candidate numeric component but differ in full
    // identity. Either/both may remain UNKNOWN; a neighboring output is no proof.
    std::vector<std::string> collisions;
    const std::string shared_tail(8, 'c');
    for (uint64_t i = 0; i < 128; ++i) {
        collisions.push_back(Square(i) + shared_tail + std::string(1, '\0'));
        collisions.push_back(Square(i) + shared_tail + std::string(1, '\xff'));
    }
    collisions = Sorted(std::move(collisions));
    StableGeneratorMembership aliases(collisions, 16, 4096, 3, 2, kBudget);
    sequence = 0;
    for (uint64_t i = 0; i < 128; ++i) {
        Check(!aliases.current(Square(i) + shared_tail + "x"), "same-component different-byte false positive");
        const auto first = Square(i) + shared_tail + std::string(1, '\0');
        const auto second = Square(i) + shared_tail + std::string(1, '\xff');
        aliases.set(first, false, ++sequence);
        Check(!aliases.current(first), "canonical alias survived deletion");
        aliases.set(second, false, ++sequence);
        Check(!aliases.current(second), "second full-key alias survived deletion");
    }
    Check(aliases.certified_entries() == 0, "alias fixture leaves duplicate occupied certificates");

    // A genuine long-key model must still compare its entire4096-byte output.
    std::string prefix(4088, '\xff');
    prefix[10] = '\0';
    std::vector<std::string> long_keys;
    for (uint64_t i = 0; i < 128; ++i) long_keys.push_back(prefix + Square(i));
    StableGeneratorMembership long_model(long_keys, 16, 4096, 3, 2, kBudget);
    for (uint64_t i = 0; i < 128; ++i) {
        auto altered = long_keys[i];
        altered[2048] ^= 1;
        Check(!long_model.current(altered), "long-key identity comparison omitted literal context");
    }
    Check(!long_model.current(prefix + Square(128)), "long generated nonmember accepted before insertion");
}

inline void RandomizedHistory() {
    const auto keys = Quadratic();
    StableGeneratorMembership model(keys, 16, 4096, 3, 2, kBudget);
    std::set<std::string> live(keys.begin(), keys.end());
    std::vector<std::set<std::string>> history{live};
    std::mt19937_64 random(930281);
    for (uint64_t sequence = 1; sequence <= 160; ++sequence) {
        const auto key = Square(random() % 256);
        const bool present = random() & 1;
        model.set(key, present, sequence);
        if (present) live.insert(key); else live.erase(key);
        history.push_back(live);
        for (uint64_t i = 0; i < 256; i += 5) {
            const auto query = Square(i);
            for (uint64_t snapshot : {uint64_t{0}, sequence/2, sequence})
                if (model.contains(query, snapshot))
                    Check(history[snapshot].count(query), "randomized snapshot false positive");
            const auto changed = Number(i*i + 3);
            if (!live.count(changed)) Check(!model.current(changed), "nearby nongenerated identity accepted");
        }
        Check(model.certified_entries() <= live.size(), "randomized duplicate live certificates");
        Check(model.memory().requested <= kBudget, "randomized occupancy exceeds budget");
    }
}

} // namespace stable_generator_tests

inline void RunStableGeneratorTests() {
    stable_generator_tests::ExtrapolationAndRevocation();
    stable_generator_tests::SnapshotFloorsAndValidation();
    stable_generator_tests::BoundedStorageAndPrefixCrossing();
    stable_generator_tests::ArbitraryBytesAndCanonicalAliases();
    stable_generator_tests::RandomizedHistory();
}
