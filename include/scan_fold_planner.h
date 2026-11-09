#pragma once

#include "preterminal_fold_policy.h"
#include "scan_fold_policy.h"
#include "rolling_fold_policy.h"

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
    // Rolling topology facts, already validated against immutable metadata.
    // A blocked promotion must accumulate through its feeder instead.
    bool rolling_growth = false;
    bool promotion_blocked = false;
    uint32_t fanout = 0;
    // Ownership/recency permits a fresh-value resident replacement on this
    // edge. Group sizing is evaluated only after all source tiers are priced.
    bool grouped_resident_legal = false;
    uint64_t largest_pages = 0;
    bool sibling_coalescence_legal = false;
    // The bounded complete-source path can promote a contiguous disk group
    // into an existing free destination value without rewriting a resident.
    bool grouped_source_legal = false;
    // The configured oversized-incoming optimization can replace the one
    // rolling bottom resident on this edge. Price that resident now instead
    // of manufacturing an intermediate sibling and a later bottom rewrite.
    bool oversized_resident_legal = false;
};

struct ScanFoldPlan {
    uint32_t source_tier = 0;
    ScanFoldPolicy::Target target;
    bool grow_resident = false;
    // UINT32_MAX means the existing single-source plan. A grouped plan owns
    // the complete contiguous range [first_source_tier, source_tier].
    uint32_t first_source_tier = UINT32_MAX;
    bool same_tier = false;
};

// The resident is a real input and disappears into the same output. A single
// incoming run can therefore coalesce; a plain one-run promotion cannot.
// Share this rule with claim validation so a legal plan is actually runnable.
inline bool ScanFoldHasEnoughInputs(size_t incoming_runs, bool grows_resident,
                                    size_t minimum_runs) {
    return incoming_runs >= std::max(size_t{2}, minimum_runs) -
        static_cast<size_t>(grows_resident);
}

// Coalesce substantial siblings. The
// smaller siblings must form a geometric batch relative to the largest one;
// a newly arrived tiny run is still grown independently by the existing path.
// Traffic pressure and full rewrite cost remain separate admission tests.
inline bool ScanSiblingBatchAmortized(uint64_t pages, uint64_t largest, uint32_t fanout) {
    return fanout >= 2 && largest != 0 && pages > largest &&
        pages - largest >= largest / fanout + (largest % fanout != 0);
}

// Bottom work needs BOTH a substantial incoming cohort relative to the
// bottom and substantial smaller siblings relative to its largest source.
// Otherwise an old giant source can satisfy the first condition by itself,
// and a microscopic second arrival authorizes rewriting the entire database.
// Use the same existing fanout-derived batch rule as sibling coalescence;
// young-run growth remains available while that batch accumulates. Required
// capacity progress is a separate decision, not an optional scan exception.
inline bool ScanBottomFoldAmortized(uint64_t bottom_pages, uint64_t incoming_pages,
                                   uint64_t largest_source_pages, uint32_t fanout) {
    return bottom_pages != 0 &&
        incoming_pages >= bottom_pages / 2u + bottom_pages % 2u &&
        ScanSiblingBatchAmortized(incoming_pages, largest_source_pages, fanout);
}

inline std::vector<ScanFoldPlan> PlanSiblingScanFolds(
    const std::vector<ScanFoldLevel>& levels, uint32_t minimum_runs) {
    std::vector<ScanFoldPlan> plans;
    for (size_t t = 1; t + 1 < levels.size(); ++t) {
        const auto& source = levels[t];
        if (!source.complete || !source.sibling_coalescence_legal ||
            !ScanFoldHasEnoughInputs(source.runs, false, minimum_runs) ||
            source.runs >= source.fanout || source.pages > UINT64_MAX / 2 ||
            !ScanSiblingBatchAmortized(source.pages, source.largest_pages, source.fanout)) continue;
        plans.push_back({static_cast<uint32_t>(t),
            {2 * source.pages, source.runs - 1, source.pages - source.largest_pages, true},
            false, UINT32_MAX, true});
    }
    return plans;
}

inline std::vector<ScanFoldPlan> PlanScanFolds(
    const std::vector<ScanFoldLevel>& levels, uint32_t minimum_runs,
    bool singleton_bottom = true, const ScanFoldPolicy* pressure = nullptr) {
    std::vector<ScanFoldPlan> plans;
    plans.reserve(levels.size());
    // L0's active-set close is added by Database. Include a legal amortized
    // bottom fold in the SAME cost/pressure comparison, rather than hiding it
    // while a scan-heavy workload stays stuck on several large runs.
    for (size_t t = 1; t + 1 < levels.size(); ++t) {
        const auto& source = levels[t];
        const auto& destination = levels[t + 1];
        const bool priced_growth = source.pages <= UINT64_MAX / 2 &&
            destination.youngest_pages <= UINT64_MAX / 2 - source.pages;
        const ScanFoldPolicy::Target growth_target = priced_growth
            ? ScanFoldPolicy::Target{2 * (source.pages + destination.youngest_pages),
                                     source.runs, source.pages, true} : ScanFoldPolicy::Target{};
        // Pressure can justify growth beyond the nominal per-run size. It
        // cannot bypass bottom protection, ownership, or destination capacity.
        const bool pressure_growth = pressure && t + 2 < levels.size() &&
            source.grouped_resident_legal && destination.complete &&
            destination.runs != 0 && destination.runs < destination.fanout &&
            destination.youngest_pages != 0 && pressure->CanStart(growth_target);
        if ((source.promotion_blocked && !pressure_growth) || !source.complete || source.runs == 0 ||
            source.pages == 0) continue;
        uint64_t inputs = source.pages;
        uint32_t removed = source.runs - 1;
        bool grow = false;
        if (!singleton_bottom && t + 2 == levels.size() &&
            source.oversized_resident_legal) {
            if (!destination.complete || destination.runs != 1 ||
                !source.output_has_room ||
                !ShouldFoldOversizedIncoming(source.pages, destination.pages) ||
                !ScanFoldHasEnoughInputs(source.runs, true, minimum_runs) ||
                destination.pages > UINT64_MAX - inputs)
                continue;
            inputs += destination.pages;
            if (inputs > UINT64_MAX / 2) continue;
            plans.push_back({static_cast<uint32_t>(t),
                {2 * inputs, source.runs, source.pages, true}, true});
            // An unfunded combined job is not permission to omit its resident
            // from the price and take the ordinary sibling-producing path.
            continue;
        }
        if (singleton_bottom && t + 2 == levels.size()) {
            if (!ScanFoldHasEnoughInputs(source.runs, false, minimum_runs) ||
                !source.bottom_fold_legal || source.runs != 2 ||
                !destination.complete || destination.runs != 1 ||
                !ScanBottomFoldAmortized(destination.pages, source.pages,
                                         source.largest_pages, source.fanout) ||
                destination.pages > UINT64_MAX - inputs) continue;
            inputs += destination.pages;
            if (inputs > UINT64_MAX / 2) continue;
            plans.push_back({static_cast<uint32_t>(t),
                {2 * inputs, source.runs,
                 pressure && pressure->mode() == OptionalCompactionMode::kPaced ? source.pages : 0}, false});
            continue;
        }
        if (source.rolling_growth || pressure_growth || (singleton_bottom && t + 3 == levels.size() && source.resident_growth_legal &&
            destination.complete && levels.back().complete &&
            (destination.runs == 1 || destination.runs == 2) &&
            levels.back().runs == 1 &&
            ShouldFoldPreterminalResident(levels.back().pages, source.pages,
                                          destination.youngest_pages, 2))) {
            if (destination.youngest_pages > UINT64_MAX - inputs) continue;
            inputs += destination.youngest_pages;
            ++removed;
            grow = true;
        }
        if (!ScanFoldHasEnoughInputs(source.runs, grow, minimum_runs)) continue;
        // A full destination is usable only through the already-validated
        // stable young-value replacement, never a third logical route value.
        if (!source.output_has_room && !grow) continue;
        if (inputs > UINT64_MAX / 2) continue;
        plans.push_back({static_cast<uint32_t>(t),
            {2 * inputs, removed, grow ? source.pages : 0,
             pressure_growth && !source.rolling_growth}, grow});
    }
    return plans;
}

// Complete disk tiers only. L0's open/closing generation has a separate owner
// and cannot be swept into this plan just because some of its files exist.
// The destination is strictly ABOVE the bottom; its capacity never changes.
inline std::vector<ScanFoldPlan> PlanGroupedScanFolds(
    const std::vector<ScanFoldLevel>& levels, uint32_t minimum_runs,
    const ScanFoldPolicy* pressure = nullptr) {
    std::vector<ScanFoldPlan> plans;
    for (size_t last = 2; last + 2 < levels.size(); ++last) {
        if (!levels[last].complete || levels[last].runs == 0 || levels[last].pages == 0)
            continue;
        const auto& destination = levels[last + 1];
        const bool promote = levels[last].grouped_source_legal &&
            levels[last].output_has_room && !levels[last].promotion_blocked &&
            destination.complete && destination.runs < destination.fanout;
        const bool grow = levels[last].grouped_resident_legal &&
            destination.complete && destination.runs != 0 &&
            destination.runs < destination.fanout && destination.youngest_pages != 0;
        if (!promote && !grow) continue;
        uint64_t pages = levels[last].pages;
        uint64_t runs = levels[last].runs;
        uint32_t populated = 1;
        for (size_t first = last; first-- > 1;) {
            const auto& source = levels[first];
            if (!source.complete || (source.runs == 0) != (source.pages == 0) ||
                source.pages > UINT64_MAX - pages ||
                source.runs > UINT32_MAX - runs) break;
            pages += source.pages;
            runs += source.runs;
            if (source.runs == 0) continue;
            if (source.pages == 0) break;
            ++populated;
            if (promote && ScanFoldHasEnoughInputs(runs, false, minimum_runs) &&
                pages <= UINT64_MAX / 2)
                plans.push_back({static_cast<uint32_t>(last),
                    {2 * pages, static_cast<uint32_t>(runs - 1)}, false,
                    static_cast<uint32_t>(first)});
            if (!grow || !ScanFoldHasEnoughInputs(runs, true, minimum_runs) ||
                pages > UINT64_MAX / 2 || destination.youngest_pages > UINT64_MAX / 2 - pages)
                continue;
            ScanFoldPolicy::Target target{
                2 * (pages + destination.youngest_pages), static_cast<uint32_t>(runs), pages};
            target.requires_pressure_funding = !RollingGroupedGrowthAmortized(
                pages, destination.youngest_pages, destination.fanout, populated);
            if (target.requires_pressure_funding && !(pressure && pressure->CanStart(target))) continue;
            plans.push_back({static_cast<uint32_t>(last),
                target, true, static_cast<uint32_t>(first)});
        }
    }
    return plans;
}

} // namespace axiom
