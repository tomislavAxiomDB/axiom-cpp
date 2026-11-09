#include "preterminal_fold_policy.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "preterminal fold policy: " << message << '\n';
        std::exit(1);
    }
}

void CheckInvalidInputs() {
    using axiom::ShouldFoldPreterminalResident;
    Require(!ShouldFoldPreterminalResident(0, 1, 1, 2), "accepted empty bottom");
    Require(!ShouldFoldPreterminalResident(100, 0, 1, 2), "accepted empty incoming");
    Require(!ShouldFoldPreterminalResident(100, 1, 0, 2), "accepted empty resident");
    Require(!ShouldFoldPreterminalResident(100, 1, 1, 0), "accepted zero fanout");
    Require(!ShouldFoldPreterminalResident(100, 1, 1, 1), "accepted unit fanout");
    Require(!ShouldFoldPreterminalResident(1, 1, 1, 2), "accepted no geometric room");
}

void CheckThresholds() {
    using axiom::ShouldFoldPreterminalResident;
    Require(ShouldFoldPreterminalResident(100, 2, 18, 2),
            "rejected exact even cost boundary");
    Require(!ShouldFoldPreterminalResident(100, 2, 19, 2),
            "accepted value above cost boundary");
    Require(ShouldFoldPreterminalResident(13, 1, 4, 2),
            "rejected odd square below cost threshold");
    Require(!ShouldFoldPreterminalResident(12, 1, 4, 2),
            "rounded odd square down at cost threshold");

    Require(ShouldFoldPreterminalResident(100, 20, 30, 2),
            "rejected exact geometric boundary");
    Require(!ShouldFoldPreterminalResident(100, 20, 31, 2),
            "accepted value beyond geometric boundary");
    Require(ShouldFoldPreterminalResident(101, 20, 30, 2),
            "rejected integer geometric bound");
    Require(!ShouldFoldPreterminalResident(101, 20, 31, 2),
            "rounded nonintegral geometric bound up");

    // Equal-size records make counts proportional to pages here. The observed
    // small pre-terminal populations should consolidate without the 2B bottom.
    Require(ShouldFoldPreterminalResident(2000000000, 12855913, 8636944, 2),
            "rejected pathological small cohort");
    Require(!ShouldFoldPreterminalResident(2000000000, 1000000, 100000000, 2),
            "accepted repeated tiny rewrite of an oversized resident");
    Require(!ShouldFoldPreterminalResident(2000000000, 600000000, 500000000, 2),
            "accepted oversized geometric cohort");
}

void CheckWideArithmetic() {
    using axiom::ShouldFoldPreterminalResident;
    constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
    Require(!ShouldFoldPreterminalResident(maximum, maximum, maximum, 2),
            "accepted overflowing sum");
    Require(!ShouldFoldPreterminalResident(maximum, maximum - 1, 2, 2),
            "accepted minimally overflowing sum");
    Require(!ShouldFoldPreterminalResident(maximum, maximum - 1, 1, 2),
            "accepted full-width sum outside geometric bound");
    Require(ShouldFoldPreterminalResident(maximum, maximum / 4, maximum / 4, 2),
            "overflowed full-width products");
    Require(ShouldFoldPreterminalResident(maximum, 1, 6074000998ULL, 2),
            "rejected floor square root at uint64 bottom limit");
    Require(!ShouldFoldPreterminalResident(maximum, 1, 6074000999ULL, 2),
            "accepted value above full-width square-root threshold");
    constexpr uint32_t widest_fanout = std::numeric_limits<uint32_t>::max();
    const uint64_t share = maximum / widest_fanout;
    Require(ShouldFoldPreterminalResident(maximum, 1, share - 1, widest_fanout),
            "overflowed full-width fanout division");
    Require(!ShouldFoldPreterminalResident(maximum, 1, share, widest_fanout),
            "accepted value above full-width fanout share");
}

void CheckSmallDomainExhaustively() {
    // Independent bounded arithmetic checks both inequalities, including every
    // nearby integer rounding case, without relying on the helper's division.
    for (uint64_t bottom = 0; bottom <= 64; ++bottom) {
        for (uint64_t incoming = 0; incoming <= 24; ++incoming) {
            for (uint64_t resident = 0; resident <= 24; ++resident) {
                for (uint32_t fanout = 0; fanout <= 8; ++fanout) {
                    const uint64_t sum = incoming + resident;
                    const bool expected = bottom != 0 && incoming != 0 &&
                        resident != 0 && fanout >= 2 &&
                        sum * fanout <= bottom &&
                        sum * sum <= 2 * bottom * incoming;
                    Require(axiom::ShouldFoldPreterminalResident(
                                bottom, incoming, resident, fanout) == expected,
                            "disagrees with exact bounded arithmetic");
                }
            }
        }
    }
}

void CheckRequiredProgress() {
    using axiom::ShouldGrowPreterminalForProgress;
    // A one-percent accumulated cohort cannot justify rewriting the bottom,
    // even when repeatedly growing its newest run is not an optional win.
    Require(ShouldGrowPreterminalForProgress(15000000000ULL, 100000,
                157205206, 100000000, 2), "small required cohort forced bottom rewrite");
    Require(ShouldGrowPreterminalForProgress(10000, 100, 300, 200, 2),
            "young run overtaking its sibling blocked required progress");
    Require(ShouldGrowPreterminalForProgress(10000, 10000, 300, 200, 2),
            "incoming work prevented small resident cohort from growing");
    Require(!ShouldGrowPreterminalForProgress(10000, 1, 5000, 4999, 2),
            "substantial cohort ignored normal cost comparison");
    Require(ShouldGrowPreterminalForProgress(10000, 100, 7500, 200, 2),
            "substantial cohort lost an economical young growth path");
    Require(!ShouldGrowPreterminalForProgress(0, 1, 2, 1, 2) &&
            !ShouldGrowPreterminalForProgress(100, 0, 2, 1, 2) &&
            !ShouldGrowPreterminalForProgress(100, 1, 0, 0, 2) &&
            !ShouldGrowPreterminalForProgress(100, 1, 1, 2, 2) &&
            !ShouldGrowPreterminalForProgress(100, 1, 2, 1, 1),
            "required growth accepted invalid footprint or geometry");
    constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
    Require(!ShouldGrowPreterminalForProgress(maximum, maximum, 2, 2, 2),
            "required growth accepted overflowing output");
    Require(ShouldGrowPreterminalForProgress(maximum, 1, maximum / 2, 2, 2),
            "required growth rounded odd geometric threshold down");
}

}  // namespace

int main() {
    CheckInvalidInputs();
    CheckThresholds();
    CheckWideArithmetic();
    CheckSmallDomainExhaustively();
    CheckRequiredProgress();
    std::cout << "preterminal fold policy passed\n";
    return 0;
}
