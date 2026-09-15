#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace axiom::detail {

// This chooses work, not visibility or memory authority. The caller must still
// prove BatchPublished and fund the complete mutation before dispatch. Normal
// work keeps its coalesced target. Spare workers may consume substantial sealed
// prefixes instead of saving all sub-target work for EOF. Half-target minimums
// bound the extra number of mutations; they never seal a writer's partial block.
inline size_t PlanStreamingRouteBatchRecords(uint64_t ready, size_t target,
                                             size_t block_records, bool final,
                                             bool opportunistic,
                                             size_t* pending_partial = nullptr) {
    if (block_records == 0 || target == 0 || target % block_records != 0)
        throw std::invalid_argument("invalid streaming route batch target");
    if (ready >= target) return target;
    if (final) return static_cast<size_t>(ready);
    if (!opportunistic) return 0;
    const size_t blocks = target / block_records;
    const size_t minimum = (blocks / 2u + blocks % 2u) * block_records;
    if (ready < minimum) return 0;
    const size_t selected = static_cast<size_t>(ready - ready % block_records);
    // Appends must not move a blocked batch's header probe on every frontier.
    // Pin the first eligible target until its owner successfully submits work;
    // that owner clears the cache after ANY admission, including full/final.
    if (pending_partial == nullptr) return selected;
    if (*pending_partial == 0) *pending_partial = selected;
    return *pending_partial;
}

}  // namespace axiom::detail
