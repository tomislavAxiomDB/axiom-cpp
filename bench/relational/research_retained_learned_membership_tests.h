#pragma once

#include "research_retained_learned_membership.h"
#include "research_learned_membership_tests.h"

inline void RunRetainedLearnedSelfTests() {
    using namespace learned_membership_tests;
    using exactkeys::RetainedLearnedMembership;
    for (unsigned degree : {0U, 1U, 3U}) {
        // Singleton blocks make this small semantics fixture fully certified.
        RetainedLearnedMembership retained({"", "a", "b"}, 1, 4096, degree, true, 0);
        Check(retained.certified_entries() == 3, "retained initial certificates");
        retained.set("a", false, 1);
        retained.set("a", true, 2);
        const std::string fresh("new\0\xff", 5);
        retained.set(fresh, true, 3);
        Check(!retained.current("a") && !retained.current(fresh), "retained insertion accepted early");
        retained.reset_stats();
        const auto current = Sorted({"", "a", "b", fresh});
        retained.rebuild(current, 3);
        Check(retained.stats().queries == 0 && retained.stats().search_fallbacks == 0,
              "retained filtering polluted query statistics");
        Check(retained.layer_count() == 2 && retained.certified_entries() == current.size(),
              "retained rebuild did not preserve and extend certificates");
        for (const auto& key : current) {
            Check(retained.current(key), "retained rebuilt member missing");
            Check(!retained.contains(key, 2), "retained global source floor ignored");
        }
        Check(retained.stats().queries == current.size() * 2,
              "retained stats count layer probes as public queries");
        retained.set("a", false, 4);
        Check(!retained.current("a"), "retained deletion did not revoke newer layer");
        retained.set("a", true, 5);
        Check(!retained.current("a"), "retained reinsertion revived older coordinate");
        retained.rebuild(current, 5);
        Check(retained.current("a") && retained.layer_count() == 3, "retained second recertification failed");
        retained.set("a", false, 6);
        Check(!retained.current("a"), "retained deletion failed across all layers");
        const auto source = retained.source_seq();
        Throws<std::invalid_argument>([&] { retained.rebuild(current, 5); }, "retained stale rebuild accepted");
        Throws<std::invalid_argument>([&] { retained.rebuild({"b", "b"}, 6); }, "retained duplicate source accepted");
        Throws<std::invalid_argument>([&] { retained.rebuild({"b", ""}, 6); }, "retained unsorted source accepted");
        Throws<std::invalid_argument>([&] { retained.set(std::string(4097, 'x'), true, 100); },
                                      "retained oversize mutation accepted");
        Check(retained.source_seq() == source && !retained.current("a"), "retained rejection changed state");
        // A snapshot claiming an unobserved deletion cannot be published while
        // retaining the old positive proof. All mutations must be tracked.
        Throws<std::invalid_argument>([&] { retained.rebuild({}, 6); },
                                      "retained rebuild hid missed deletion hooks");
        retained.set("", false, 7); retained.set("b", false, 8); retained.set(fresh, false, 9);
        retained.rebuild({}, 9);
        Check(!retained.certified_entries() && !retained.current("b"), "retained empty source failed");
        Check(retained.last_rebuild_peak().requested >= retained.memory().requested,
              "retained peak excludes current memory");
    }

    // Exact constant predictions do not land on either zero or two when both
    // are in one block. A zero-benefit model must not be retained.
    RetainedLearnedMembership useless({Number(0), Number(2)}, 2, 4096, 0, true, 0);
    Check(!useless.valid_entries() && !useless.layer_count() && useless.discarded_layers() == 1,
          "retained zero-benefit initial model was kept");
    useless.rebuild({Number(0), Number(2)}, 0);
    Check(!useless.layer_count() && useless.discarded_layers() == 2,
          "retained zero-benefit rebuilt model was kept");
    Check(useless.last_rebuild_peak().requested > useless.memory().requested,
          "discarded model training was omitted from peak");

    std::vector<std::string> quadratic;
    for (uint64_t i = 0; i < 256; ++i) quadratic.push_back(Number(i * i));
    RetainedLearnedMembership learned(quadratic, 64, 4096, 3, true, 0);
    const size_t original = learned.certified_entries();
    Check(original * 10 > quadratic.size() * 9, "retained quadratic model failed training");
    std::set<std::string> state(quadratic.begin(), quadratic.end());
    std::vector<std::set<std::string>> history{state};
    std::mt19937_64 random(18539);
    for (uint64_t sequence = 1; sequence <= 80; ++sequence) {
        const uint64_t value = random() % 320;
        const auto key = Number(value * value);
        const bool present = random() & 1;
        learned.set(key, present, sequence);
        if (present) state.insert(key); else state.erase(key);
        history.push_back(state);
        if (sequence % 20 == 0) {
            const size_t before = learned.certified_entries();
            const std::vector<std::string> current(state.begin(), state.end());
            learned.rebuild(current, sequence);
            Check(learned.certified_entries() >= before, "retained rebuild lost existing certificates");
        }
        for (uint64_t value = 0; value < 320; value += 7) {
            const auto query = Number(value * value);
            for (uint64_t snapshot : {uint64_t{0}, sequence / 2, sequence}) {
                if (learned.contains(query, snapshot))
                    Check(snapshot >= learned.source_seq() && history[snapshot].count(query),
                          "retained history false positive");
            }
            Check(!learned.current(Number(value * value + 3)), "retained adversarial false positive");
        }
        Check(learned.certified_entries() <= state.size(), "retained duplicate live certificates");
    }
    Check(!learned.raw_payload_bytes() && !learned.residual_payload_bytes(),
          "retained layer stored lossless payloads");
}
