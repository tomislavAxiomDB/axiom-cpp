#pragma once

#include "preterminal_fold_policy.h"
#include "scan_fold_policy.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace axiom {

// One read-only snapshot of the live topology. Database supplies ownership,
// recency and capacity facts; this planner neither reserves nor changes them.
// Cost includes every input that the existing execution path would rewrite.
// There are no credits, per-tier histories, or timers to accumulate/reset.
struct ScanFoldLevel {
    uint64_t pages = 0;
    uint64_t youngest_pages = 0;
    uint32_t runs = 0;
    bool complete = false;
    bool output_has_room = false;
    // The young-resident ownership/recency path is legal on this edge. Its
    // payload/amortization condition is evaluated against the bottom below.
    bool resident_growth_legal = false;
    // A full two-run penultimate cohort and its one complete stable bottom
    // satisfy the normal ownership/recency path. Payload amortization below
    // is separate from this legality check.
    bool bottom_fold_legal = false;
};

struct ScanFoldPlan {
    uint32_t source_tier = 0;
    ScanFoldPolicy::Target target;
    bool grow_resident = false;
};

// A scan-funded bottom rewrite must consume a geometrically substantial
// cohort, not merely the arrival that occupied a second ID. At the existing
// two-run penultimate fanout, incoming >= bottom/2 bounds read+write work by
// six times incoming bytes. Every repeated rewrite must accumulate that mass
// again; no credits, elapsed-time horizon, history reset or new tuning knob.
inline bool ScanBottomFoldAmortized(uint64_t bottom_pages, uint64_t incoming_pages) {
    return bottom_pages != 0 && incoming_pages != 0 &&
        incoming_pages >= bottom_pages / 2u + bottom_pages % 2u;
}

inline std::vector<ScanFoldPlan> PlanScanFolds(
    const std::vector<ScanFoldLevel>& levels, uint32_t minimum_runs,
    bool singleton_bottom = true) {
    std::vector<ScanFoldPlan> plans;
    plans.reserve(levels.size());
    // L0's active-set close is added by Database. Include a legal amortized
    // bottom fold in the SAME cost/pressure comparison, rather than hiding it
    // while a scan-heavy workload stays stuck on several large runs.
    for (size_t t = 1; t + 1 < levels.size(); ++t) {
        const auto& source = levels[t];
        if (!source.complete || source.runs < std::max(2u, minimum_runs) ||
            source.pages == 0) continue;
        uint64_t inputs = source.pages;
        uint32_t removed = source.runs - 1;
        bool grow = false;
        const auto& destination = levels[t + 1];
        if (singleton_bottom && t + 2 == levels.size()) {
            if (!source.bottom_fold_legal || source.runs != 2 ||
                !destination.complete || destination.runs != 1 ||
                !ScanBottomFoldAmortized(destination.pages, source.pages) ||
                destination.pages > UINT64_MAX - inputs) continue;
            inputs += destination.pages;
            if (inputs > UINT64_MAX / 2) continue;
            plans.push_back({static_cast<uint32_t>(t), {2 * inputs, source.runs}, false});
            continue;
        }
        if (singleton_bottom && t + 3 == levels.size() && source.resident_growth_legal &&
            destination.complete && levels.back().complete &&
            (destination.runs == 1 || destination.runs == 2) &&
            levels.back().runs == 1 &&
            ShouldFoldPreterminalResident(levels.back().pages, source.pages,
                                          destination.youngest_pages, 2)) {
            if (destination.youngest_pages > UINT64_MAX - inputs) continue;
            inputs += destination.youngest_pages;
            ++removed;
            grow = true;
        }
        // A full destination is usable only through the already-validated
        // stable young-value replacement, never a third logical route value.
        if (!source.output_has_room && !(grow && destination.runs == 2)) continue;
        if (inputs > UINT64_MAX / 2) continue;
        plans.push_back({static_cast<uint32_t>(t), {2 * inputs, removed}, grow});
    }
    return plans;
}

} // namespace axiom
