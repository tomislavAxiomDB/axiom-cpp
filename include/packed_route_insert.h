#pragma once

#include "packed_route_bits.h"

namespace axiom::detail {

struct PackedRouteBackwardSpan : PackedRouteRunSpan {
    uint32_t examined = 0;
};

// Reverse counterpart of CopyPackedRouteRuns. Ends are exclusive bit offsets;
// the source ends at a run boundary and contains available_entries. Copy the
// final requested runs, preserving their order. A preceding run's final marker
// locates the left boundary but is NOT copied. If no preceding run remains,
// the valid source beginning is the boundary. On underrun return the complete
// valid extent and observed runends, allowing the caller's conservation check.
// Storage is disjoint or overlaps rightwards (destination end >= source end).
// Every source word is loaded before its destination write. No padding reads,
// dynamic scratch or writes to an identical span, including its boundary bits.
inline PackedRouteBackwardSpan CopyPackedRouteRunsBackward(
    uint8_t* dst, size_t dst_end, const uint8_t* src, size_t src_end,
    uint32_t available_entries, uint32_t requested_runends,
    const PackedRouteRunCopyLayout& layout) {
    PackedRouteBackwardSpan result;
    if (requested_runends == 0 || available_entries == 0 || !layout.supported())
        return result;
    const bool same_span = dst == src && dst_end == src_end;
    while (result.entries < available_entries) {
        uint32_t entries = std::min(layout.entries_per_word,
                                   available_entries - result.entries);
        uint32_t bits = entries * layout.bits_per_entry;
        uint64_t packed = LoadPackedRouteWord(src, src_end - bits, bits);
        result.examined += entries;
        uint64_t runends = packed & layout.runend_mask;
        const uint32_t found = static_cast<uint32_t>(__builtin_popcountll(runends));
        const uint32_t wanted = requested_runends - result.runends;
        const bool boundary = found > wanted;
        if (boundary) {
            // Skip the wanted trailing runends. The next marker ends the
            // preceding run, so only entries strictly AFTER it are copied.
            for (uint32_t remaining = wanted; remaining != 0; --remaining)
                runends ^= UINT64_C(1) << (63u - __builtin_clzll(runends));
            const uint32_t preceding = 63u - __builtin_clzll(runends);
            const uint32_t skip = preceding / layout.bits_per_entry + 1u;
            entries -= skip;
            bits = entries * layout.bits_per_entry;
            // entries0 can otherwise shift the loaded word by64.
            packed = entries == 0 ? 0 : packed >> (skip * layout.bits_per_entry);
            result.runends += wanted;
        } else {
            result.runends += found;
        }
        if (!same_span && bits != 0)
            StorePackedRouteWord(dst, dst_end - bits, packed, bits);
        result.entries += entries;
        src_end -= bits;
        dst_end -= bits;
        if (boundary) break;
    }
    return result;
}

struct PackedRoutePrependResult {
    uint64_t resident_entries_examined = 0;
    uint32_t resident_entries_moved = 0;
    uint32_t inserted = 0;
    bool complete = false;
};

// Ordinary sorted batch prepend with caller-owned sufficient capacity. The
// caller owns the physical chunk lock and allocator pin, has frozen widths,
// and supplies the exact new count. selected() filters retained actions;
// slot_for() is nondecreasing for selected records; word_for() returns the
// already-encoded lookahead/value (continuation is replaced here).
//
// Walk slot groups backwards and move each resident interval once, then emit
// that slot's newcomers in reverse output order. dst_cursor >= src_cursor is
// maintained until they meet; the remaining unchanged prefix is never copied.
// This produces exactly [reverse(newcomers), old run] per slot. There is no
// per-entry workspace, allocation, synchronization or ownership transition.
// The rounded-four-entry read padding remains the caller's responsibility.
// A false result is structural/input corruption, NOT permission to retry after
// partial mutation; production callers must fail their conservation check.
template <class SlotFor, class WordFor, class Selected>
inline PackedRoutePrependResult PrependPackedRoutesInPlace(
    uint8_t* data, uint8_t* bitmap, uint32_t slot_count,
    uint32_t old_count, uint32_t new_count, size_t begin, size_t end,
    const PackedRouteRunCopyLayout& layout,
    SlotFor slot_for, WordFor word_for, Selected selected) {
    PackedRoutePrependResult result;
    if (!layout.supported() || new_count < old_count || begin > end)
        return result;
    uint32_t source_cursor = old_count;
    uint32_t destination_cursor = new_count;
    uint32_t old_slot_cursor = slot_count;

    auto copy_runs = [&](uint32_t count) {
        if (count == 0) return true;
        const auto copied = CopyPackedRouteRunsBackward(
            data, size_t{destination_cursor} * layout.bits_per_entry,
            data, size_t{source_cursor} * layout.bits_per_entry,
            source_cursor, count, layout);
        if (copied.runends != count) return false;
        source_cursor -= copied.entries;
        destination_cursor -= copied.entries;
        result.resident_entries_examined += copied.examined;
        result.resident_entries_moved += copied.entries;
        return true;
    };

    while (end > begin) {
        while (end > begin && !selected(end - 1u)) --end;
        if (end == begin) break;
        const uint32_t slot = slot_for(end - 1u);
        if (slot >= old_slot_cursor) return result;
        size_t group_begin = end - 1u;
        while (group_begin > begin) {
            const size_t prior = group_begin - 1u;
            if (selected(prior) && slot_for(prior) != slot) break;
            --group_begin;
        }

        uint32_t intervening_runs = 0;
        for (uint32_t from = slot + 1u; from < old_slot_cursor;) {
            const uint32_t bits = std::min(64u - (from & 63u),
                                           old_slot_cursor - from);
            intervening_runs += static_cast<uint32_t>(__builtin_popcountll(
                LoadPackedRouteWord(bitmap, from, bits)));
            from += bits;
        }
        if (!copy_runs(intervening_runs)) return result;
        const uint8_t mask = static_cast<uint8_t>(1u << (slot & 7u));
        const bool occupied = (bitmap[slot >> 3u] & mask) != 0;
        if (occupied && !copy_runs(1)) return result;

        bool first = true;
        for (size_t i = group_begin; i < end; ++i) {
            if (!selected(i)) continue;
            if (destination_cursor <= source_cursor) return result;
            --destination_cursor;
            const uint64_t packed = (word_for(i) & ~UINT64_C(1)) |
                                    static_cast<uint64_t>(!occupied && first);
            StorePackedRouteWord(data,
                size_t{destination_cursor} * layout.bits_per_entry,
                packed, layout.bits_per_entry);
            first = false;
            ++result.inserted;
        }
        bitmap[slot >> 3u] |= mask;
        old_slot_cursor = slot;
        end = group_begin;
    }
    result.complete = source_cursor == destination_cursor &&
                      result.inserted == new_count - old_count;
    return result;
}

}  // namespace axiom::detail
