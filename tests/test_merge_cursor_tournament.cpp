#include "merge_cursor_tournament.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

static void Require(bool value) {
    if (!value) throw std::runtime_error("merge tournament mismatch");
}

int main() {
    using axiom::detail::MergeCursorTournament;
    MergeCursorTournament tree;
    std::vector<int> keys;
    std::vector<bool> live;
    uint64_t comparisons = 0;
    auto compare = [&](size_t a, size_t b) {
        ++comparisons;
        Require(live[a] && live[b]);
        return (keys[a] > keys[b]) - (keys[a] < keys[b]);
    };
    auto verify = [&]() {
        uint64_t expected = 0;
        int minimum = 0;
        for (size_t i = 0; i < keys.size(); ++i) {
            if (!live[i]) continue;
            if (expected == 0 || keys[i] < minimum) {
                minimum = keys[i];
                expected = UINT64_C(1) << i;
            } else if (keys[i] == minimum) {
                expected |= UINT64_C(1) << i;
            }
        }
        Require(tree.MinimumContributors() == expected);
    };

    // Exhaust every small cursor state: absent or one of three equal-key
    // classes. Stable contributor order is the mask's ascending bit order.
    for (size_t n = 0; n <= 8; ++n) {
        keys.resize(n);
        live.resize(n);
        for (uint64_t state = 0; state < (UINT64_C(1) << (2 * n)); ++state) {
            uint64_t bits = state;
            for (size_t i = 0; i < n; ++i, bits >>= 2) {
                live[i] = (bits & 3) != 0;
                keys[i] = static_cast<int>(bits & 3);
            }
            tree.Reset(n, [&](size_t i) { return live[i]; }, compare);
            verify();
        }
    }

    // Model a streaming merge, including many ties, exhausted cursors,
    // changing winners and the 64th provenance bit. Advance every contributor
    // only AFTER collecting the old mask, exactly as MergePartition does.
    std::mt19937 random(20260910);
    for (size_t n : {size_t{9}, size_t{12}, size_t{16}, size_t{63}, size_t{64}}) {
        keys.assign(n, 0);
        live.assign(n, true);
        tree.Reset(n, [&](size_t i) { return live[i]; }, compare);
        for (size_t round = 0; round < 10000; ++round) {
            verify();
            uint64_t mask = tree.MinimumContributors();
            if (mask == 0) break;
            while (mask != 0) {
                const size_t i = static_cast<size_t>(__builtin_ctzll(mask));
                mask &= mask - 1;
                keys[i] += 1 + random() % 5;
                live[i] = keys[i] < 1000;
                const uint64_t before = comparisons;
                tree.Update(i, live[i], compare);
                Require(comparisons - before <= 6);
            }
        }
        verify();
        Require(tree.MinimumContributors() == 0);
    }
    bool rejected = false;
    try { tree.Reset(65, [](size_t) { return true; }, compare); }
    catch (const std::invalid_argument&) { rejected = true; }
    Require(rejected);
    std::cout << "merge cursor tournament tests passed\n";
}
