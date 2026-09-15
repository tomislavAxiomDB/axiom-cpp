#include "streaming_route_admission.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

using axiom::detail::PlanStreamingRouteBatchRecords;

static void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

static void CheckAdmissionBoundaries() {
    constexpr size_t block = 16;
    constexpr size_t target = 4 * block;
    struct Case {
        uint64_t ready;
        size_t opportunistic;
        size_t final;
    };
    // Readiness describes the sealed prefix. Before EOF, every admitted
    // extent must cover whole blocks and amortize at least half a target.
    constexpr std::array<Case, 13> cases{{
        {0, 0, 0},
        {1, 0, 1},
        {block - 1, 0, block - 1},
        {block, 0, block},
        {2 * block - 1, 0, 2 * block - 1},
        {2 * block, 2 * block, 2 * block},
        {2 * block + 1, 2 * block, 2 * block + 1},
        {3 * block - 1, 2 * block, 3 * block - 1},
        {3 * block, 3 * block, 3 * block},
        {target - 1, 3 * block, target - 1},
        {target, target, target},
        {target + 1, target, target},
        {UINT64_MAX, target, target},
    }};
    for (const auto& test : cases) {
        Require(PlanStreamingRouteBatchRecords(test.ready, target, block,
                                               false, true) == test.opportunistic,
                "opportunistic admission crossed a block/half-target boundary");
        Require(PlanStreamingRouteBatchRecords(test.ready, target, block,
                                               false, false) ==
                    (test.ready >= target ? target : 0),
                "ordinary admission accepted an incomplete target");
        for (bool opportunistic : {false, true})
            Require(PlanStreamingRouteBatchRecords(test.ready, target, block,
                                                   true, opportunistic) == test.final,
                    "final admission withheld a tail or exceeded the target");
    }
}

static void CheckOddBlockTargets() {
    constexpr size_t block = 17;
    constexpr size_t target = 5 * block;
    Require(PlanStreamingRouteBatchRecords(2 * block, target, block, false, true) == 0 &&
                PlanStreamingRouteBatchRecords(3 * block - 1, target, block,
                                               false, true) == 0 &&
                PlanStreamingRouteBatchRecords(3 * block, target, block,
                                               false, true) == 3 * block &&
                PlanStreamingRouteBatchRecords(target - 1, target, block,
                                               false, true) == 4 * block,
            "odd target did not round its minimum up to complete blocks");
    Require(PlanStreamingRouteBatchRecords(block - 1, block, block, false, true) == 0 &&
                PlanStreamingRouteBatchRecords(block, block, block, false, true) == block &&
                PlanStreamingRouteBatchRecords(1, block, block, true, false) == 1,
            "single-block target exposed an unfinished block or lost its final tail");
}

static void CheckLargeCountsAndInvalidGeometry() {
    constexpr size_t maximum = std::numeric_limits<size_t>::max();
    constexpr size_t half_up = maximum / 2 + 1;
    Require(PlanStreamingRouteBatchRecords(half_up - 1, maximum, 1,
                                           false, true) == 0 &&
                PlanStreamingRouteBatchRecords(half_up, maximum, 1,
                                               false, true) == half_up &&
                PlanStreamingRouteBatchRecords(UINT64_MAX, maximum, 1,
                                               false, true) == maximum &&
                PlanStreamingRouteBatchRecords(UINT64_MAX, maximum, 1,
                                               true, false) == maximum,
            "large readiness or half-target rounding overflowed admission");
    constexpr std::array<std::array<size_t, 2>, 5> invalid{{
        {0, 0}, {0, 16}, {64, 0}, {15, 16}, {65, 16},
    }};
    for (const auto& geometry : invalid) {
        for (const uint64_t ready : {uint64_t{0}, UINT64_MAX}) {
            for (bool final : {false, true}) {
                for (bool opportunistic : {false, true}) {
                    bool rejected = false;
                    try {
                        (void)PlanStreamingRouteBatchRecords(
                            ready, geometry[0], geometry[1], final, opportunistic);
                    } catch (const std::invalid_argument&) { rejected = true; }
                    Require(rejected, "invalid target/block geometry was accepted");
                }
            }
        }
    }
}

int main() {
    CheckAdmissionBoundaries();
    CheckOddBlockTargets();
    CheckLargeCountsAndInvalidGeometry();
    size_t pending = 0;
    Require(PlanStreamingRouteBatchRecords(32, 64, 16, false, true, &pending) == 32 &&
                pending == 32 &&
                PlanStreamingRouteBatchRecords(48, 64, 16, false, true, &pending) == 32,
            "appending moved an unpublished partial target's cached header");
    Require(PlanStreamingRouteBatchRecords(64, 64, 16, false, false, &pending) == 64 &&
                PlanStreamingRouteBatchRecords(48, 64, 16, true, false, &pending) == 48,
            "cached partial target displaced full work or hid a terminal tail");
    pending = 0; // successful submission is the only cursor-owner transition
    Require(PlanStreamingRouteBatchRecords(48, 64, 16, false, true, &pending) == 48,
            "new cursor could not choose a new substantial partial target");
    std::cout << "streaming admission boundaries, final tails and geometry passed\n";
}
