#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace axiom::detail {

// Preserve exact (promoted prefix, original entry index) order using the
// caller's existing one-uint32-per-run-entry workspace. Decode each prefix
// once before numeric sorting instead of decoding two packed entries on
// every comparison. The prefix shares that same scratch word with a relative
// index; neither the packed map nor the workspace allocation changes.
//
// A pathological run which cannot fit the relative index retains the old
// comparator. No narrower index, lost tie order, or extra scratch is allowed.
template <class Prefix>
inline void SortWidenedRunIndices(uint32_t* order, uint32_t run_start,
                                 uint32_t run_size, unsigned promoted_bits,
                                 Prefix prefix, bool pack_prefixes = true) {
    if (promoted_bits == 0 || promoted_bits >= 32 ||
        (run_size != 0 && (order == nullptr ||
                          run_size - 1u > UINT32_MAX - run_start)))
        std::abort();
    if (run_size == 0) return;
    if (run_size == 1) {
        order[0] = run_start;
        return;
    }
    const unsigned index_bits = 32u - promoted_bits;
    const uint32_t index_mask = (uint32_t{1} << index_bits) - 1u;
    if (pack_prefixes && run_size - 1u <= index_mask) {
        for (uint32_t j = 0; j < run_size; ++j) {
            const uint64_t key = prefix(run_start + j);
            if (key >= (uint64_t{1} << promoted_bits)) std::abort();
            order[j] = static_cast<uint32_t>(key << index_bits) | j;
        }
        std::sort(order, order + run_size);
        for (uint32_t j = 0; j < run_size; ++j)
            order[j] = run_start + (order[j] & index_mask);
    } else {
        for (uint32_t j = 0; j < run_size; ++j)
            order[j] = run_start + j;
        std::sort(order, order + run_size, [&](uint32_t a, uint32_t b) {
            const uint64_t prefix_a = prefix(a);
            const uint64_t prefix_b = prefix(b);
            return prefix_a != prefix_b ? prefix_a < prefix_b : a < b;
        });
    }
}

}  // namespace axiom::detail
