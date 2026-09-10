#ifndef AXIOM_COMPACTION_COHORT_ORDER_H
#define AXIOM_COMPACTION_COHORT_ORDER_H

#include <algorithm>
#include <cstdint>
#include <limits>

namespace axiom {

// Constant-space summary of the two ordering keys already used by the engine:
// Ordinary disk merges rank cursors by caller order, derived from min_seq;
// point/scan reads rank runs by max_seq. Merges with memory inputs explicitly
// use max_seq for disk cursors too. Sequence envelopes may overlap across
// cohorts; this conservative guard keeps both orderings non-interleaved.
struct CompactionCohortOrder {
    void Observe(uint64_t min_sequence, uint64_t max_sequence) {
        empty = false;
        valid = valid && min_sequence <= max_sequence;
        oldest_min = std::min(oldest_min, min_sequence);
        newest_min = std::max(newest_min, min_sequence);
        oldest_max = std::min(oldest_max, max_sequence);
        newest_max = std::max(newest_max, max_sequence);
    }

    bool StrictlyBefore(const CompactionCohortOrder& newer) const {
        return !empty && !newer.empty && valid && newer.valid &&
               newest_min < newer.oldest_min && newest_max < newer.oldest_max;
    }

    bool empty = true;
    bool valid = true;
    uint64_t oldest_min = std::numeric_limits<uint64_t>::max();
    uint64_t newest_min = 0;
    uint64_t oldest_max = std::numeric_limits<uint64_t>::max();
    uint64_t newest_max = 0;
};

inline bool CompactionFusionPreservesRecency(
    const CompactionCohortOrder& lower,
    const CompactionCohortOrder& upstream,
    const CompactionCohortOrder& resident_destination) {
    return lower.StrictlyBefore(upstream) &&
           (resident_destination.empty || resident_destination.StrictlyBefore(lower));
}

} // namespace axiom

#endif
