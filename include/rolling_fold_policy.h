#pragma once

#include <cstdint>

namespace axiom {
// Payload work, not sparse virtual SST extents or nominal level capacity.
// Division avoids overflow at the uint64 boundary. Tiny feeders cannot
// repeatedly rewrite a large resident; a fold grows it by >=5x before dedup.
inline constexpr bool ShouldFoldOversizedIncoming(uint64_t incoming_pages,
                                                  uint64_t resident_pages) {
    return resident_pages != 0 && incoming_pages / 4u >= resident_pages;
}

// Four occupied slots are not four geometrically sized runs. Size the
// penultimate cohort relative to ONE actual bottom run, not the last arrival
// or the sum of two potentially very unequal bottom siblings. Equal cohorts
// then have approximately reference/fanout pages per run. No entry-scaled
// bookkeeping or additional routing values are needed.
inline constexpr bool RollingPreterminalNeedsMass(uint64_t reference_pages,
                                                 uint64_t cohort_pages) {
    return reference_pages != 0 && cohort_pages < reference_pages;
}

// A full bottom can contain an older large run and a much smaller arrival.
// Grow the arrival from above before treating the two occupied IDs as a
// geometrically full level. The existing destination fanout defines the size
// band; no deeper reference level, extra route value or tuning knob is needed.
inline constexpr bool ShouldGrowRollingBottomSibling(
    uint64_t older_pages, uint64_t youngest_pages, uint32_t residents,
    uint32_t fanout) {
    return fanout >= 2 && residents == fanout && older_pages != 0 &&
        youngest_pages != 0 &&
        youngest_pages < older_pages / fanout + (older_pages % fanout != 0);
}

inline constexpr bool ShouldGrowRollingPreterminal(
    uint64_t reference_pages, uint64_t cohort_pages, uint64_t youngest_pages,
    uint32_t residents, uint32_t fanout) {
    if (fanout < 2 || residents == 0 || residents > fanout ||
        youngest_pages == 0 || youngest_pages > cohort_pages || reference_pages == 0)
        return false;
    // A legacy full cohort can contain several tiny siblings. Grow its
    // youngest run until the aggregate is substantial, even if that survivor
    // passes the per-run target. Rebalancing old siblings would add another
    // rewrite; their next ordinary promotion refreshes them together.
    if (residents == fanout)
        return RollingPreterminalNeedsMass(reference_pages, cohort_pages);
    const uint64_t target = reference_pages / fanout + (reference_pages % fanout != 0);
    return youngest_pages < target;
}

// Batch resident rewrites by the destination's existing fanout. Smaller
// arrivals can grow a young run one tier higher instead of repeatedly
// rewriting the much larger resident below. Foreground pressure and the
// COMPLETE read/write cost still decide whether an eligible batch executes.
inline constexpr bool RollingGrowthAmortized(uint64_t incoming_pages,
                                            uint64_t resident_pages,
                                            uint32_t fanout) {
    return fanout >= 2 && incoming_pages != 0 && resident_pages != 0 &&
        incoming_pages >= resident_pages / fanout + (resident_pages % fanout != 0);
}

// A grouped fold empties several complete source tiers in one pass. Charge
// resident work against the number of distinct tiers actually removed, not
// merely one adjacent edge. I >= R/(fanout * tiers) bounds read+write work per
// eliminated source tier by 2*(fanout+1)*I. Empty tiers buy no allowance.
// This is a bounded multi-tier candidate, never authority for a bottom rewrite
// or a replacement for the single-tier/full-feeder rules below.
inline constexpr bool RollingGroupedGrowthAmortized(
    uint64_t incoming_pages, uint64_t resident_pages, uint32_t fanout,
    uint32_t populated_source_tiers) {
    if (fanout < 2 || populated_source_tiers < 2 ||
        incoming_pages == 0 || resident_pages == 0) return false;
    const uint64_t divisor = uint64_t{fanout} * populated_source_tiers;
    return incoming_pages >= resident_pages / divisor + (resident_pages % divisor != 0);
}

// A full feeder remains eligible even below the fraction: it has no further
// run-count headroom. Partial cohorts batch at the existing fanout scale.
// Unlike the old penultimate-only rule, cheaper resident growth is available
// throughout the upper tree while that batch accumulates. This check is not
// itself scan admission and never starts work under point-only/idle traffic.
inline constexpr bool RollingGrowthScanBatchReady(
    uint64_t incoming_pages, uint64_t resident_pages, uint32_t destination_fanout,
    uint32_t source_runs, uint32_t source_fanout) {
    // One incoming run plus the resident is already a two-input merge and
    // removes one scan cursor. Batch by bytes, not the feeder's run count.
    return destination_fanout >= 2 && source_fanout >= 2 && source_runs >= 1 &&
        source_runs <= source_fanout && incoming_pages != 0 && resident_pages != 0 &&
        (source_runs == source_fanout ||
         RollingGrowthAmortized(incoming_pages, resident_pages, destination_fanout));
}
} // namespace axiom
