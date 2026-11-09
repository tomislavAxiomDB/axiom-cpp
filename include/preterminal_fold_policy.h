#ifndef AXIOM_PRETERMINAL_FOLD_POLICY_H
#define AXIOM_PRETERMINAL_FOLD_POLICY_H

#include <cstdint>
#include <limits>

namespace axiom {

// Optional scheduling policy, not permission to bypass the merge's ownership,
// recency, durability, ID-capacity, or transient-memory checks. All footprints
// use the same unit: published data pages (equivalently proportional bytes).
// This helper creates no storage and changes no routing or memory limit.
//
// For equal incoming batches b accumulated into a resident of size T, a simple
// read+write model gives amortized work T/b + 2B/T, where B is the stable bottom
// footprint. Its continuous minimum is T = sqrt(2Bb). This is an approximation:
// real merges are discrete, batches vary, and deduplication changes their size;
// it is not a guarantee of an optimal schedule or a measured performance gain.
// Bound the prospective resident both by that cost threshold and by the
// existing fanout's geometric share of the bottom. A rejected optional fold
// does not imply that a bottom merge should be started.
inline bool ShouldFoldPreterminalResident(uint64_t bottom_pages,
                                         uint64_t incoming_pages,
                                         uint64_t resident_pages,
                                         uint32_t fanout) {
    if (bottom_pages == 0 || incoming_pages == 0 || resident_pages == 0 ||
        fanout < 2 ||
        resident_pages >
            std::numeric_limits<uint64_t>::max() - incoming_pages) {
        return false;
    }
    const uint64_t prospective_pages = resident_pages + incoming_pages;
    if (prospective_pages > bottom_pages / fanout) return false;

    // S^2 <= 2Bb, expressed as ceil(S^2 / 2) <= Bb so even the
    // multiplication by two cannot overflow the full-width intermediate.
    const unsigned __int128 squared =
        static_cast<unsigned __int128>(prospective_pages) * prospective_pages;
    const unsigned __int128 half_squared_ceil = squared / 2u + squared % 2u;
    const unsigned __int128 bottom_times_incoming =
        static_cast<unsigned __int128>(bottom_pages) * incoming_pages;
    return half_squared_ceil <= bottom_times_incoming;
}

// Under write pressure a declined optional cost estimate is not permission
// to rewrite a much larger bottom. If the entire penultimate cohort is still
// below its existing geometric share, absorb the feeder into the newest
// resident using its existing replacement generation. This consumes real
// pending work without adding a logical value or reserving future capacity.
// Once that cohort has substantial mass, retain the normal cost comparison.
inline bool ShouldGrowPreterminalForProgress(uint64_t bottom_pages,
                                             uint64_t incoming_pages,
                                             uint64_t cohort_pages,
                                             uint64_t youngest_pages,
                                             uint32_t fanout) {
    if (bottom_pages == 0 || incoming_pages == 0 || youngest_pages == 0 ||
        cohort_pages < youngest_pages || fanout < 2 ||
        youngest_pages > std::numeric_limits<uint64_t>::max() - incoming_pages)
        return false;
    const uint64_t substantial = bottom_pages / fanout +
        (bottom_pages % fanout != 0);
    return cohort_pages < substantial ||
        ShouldFoldPreterminalResident(bottom_pages, incoming_pages,
                                      youngest_pages, fanout);
}

}  // namespace axiom

#endif  // AXIOM_PRETERMINAL_FOLD_POLICY_H
