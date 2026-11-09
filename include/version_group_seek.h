#pragma once

#include "bucket_metadata.h"
#include "record_page.h"

namespace axiom {

// Read(page, require_valid) returns the current page's bytes, or null on error.
// It may reuse one page buffer. On success that buffer again contains candidate.
// Ordinary pages perform exactly one read and no key decode. Only a typed
// continuation-group header requires comparing its first key. Bracket and
// binary-search its beginning through the existing valid-page bitmap, including
// across chunk/SST boundaries; do not read every page of a hot key's history.
template <typename Read>
bool RewindVersionGroup(const BucketMetadata& metadata, const uint8_t* key,
                        size_t key_size, size_t& candidate, Read&& read) {
    const size_t page_end = RecordPageEnd(metadata.page_format);
    const auto continues = [&](size_t first, bool& equal) {
        const uint8_t* page = read(first, true);
        if (!page) return false;
        size_t offset = RecordPageOffset(page, metadata.record_format);
        if (offset < 2 || offset >= page_end) return false;
        equal = false;
        if (!RecordPageContinuesGroup(page, metadata.record_format)) return true;
        size_t loaded = first;
        const auto byte = [&](uint8_t& value) {
            if (offset == page_end) {
                if (++loaded >= metadata.readable_page_limit(first)) return false;
                page = read(loaded, false);
                if (!page) return false;
                offset = 2;
            }
            value = page[offset++];
            return true;
        };
        uint64_t length = 0;
        bool complete = false;
        for (unsigned i = 0; i < 10; ++i) {
            uint8_t value;
            if (!byte(value) || length > (UINT64_MAX >> 7)) return false;
            length = (length << 7) | (value & 127);
            if (!(value & 128)) { complete = true; break; }
        }
        if (!complete || length == 0 || length > uint64_t{UINT32_MAX} + 1) return false;
        equal = length - 1 == key_size;
        for (size_t i = 0; equal && i < key_size; ++i) {
            uint8_t value;
            if (!byte(value)) return false;
            equal = value == key[i];
        }
        // A long key may have borrowed continuation bytes from the same
        // reusable buffer. Restore the requested record-start page.
        return loaded == first || read(first, true) != nullptr;
    };
    bool equal;
    if (!continues(candidate, equal)) return false;
    if (!equal) return true;

    // Before this known matching continuation, published record-start pages
    // have a monotone predicate: earlier keys/group start, then continuations
    // of this key. Probe exponentially backward to avoid scanning its history.
    const size_t origin = candidate;
    size_t high = candidate, low = 0, distance = 1;
    for (;;) {
        if (high == 0) return false; // Continuation with no preceding group.
        const size_t at = origin > distance ? origin - distance : 0;
        const size_t probe = metadata.previous_valid_page(at + 1);
        if (probe == SIZE_MAX) {
            // The group may begin after a gap before the first valid page.
            const size_t first = metadata.next_valid_page(0);
            if (first == SIZE_MAX || first >= high || !continues(first, equal) || equal)
                return false;
            low = first;
            break;
        }
        if (!continues(probe, equal)) return false;
        if (!equal) { low = probe; break; }
        high = probe;
        distance = distance > origin / 2 ? origin : distance * 2;
    }
    while (high - low > 1) {
        const size_t middle = low + (high - low) / 2;
        const size_t probe = metadata.previous_valid_page(middle + 1);
        if (probe == SIZE_MAX || probe <= low) { low = middle; continue; }
        if (!continues(probe, equal)) return false;
        if (equal) high = probe; else low = middle;
    }
    candidate = metadata.previous_valid_page(high);
    return candidate != SIZE_MAX && read(candidate, true) != nullptr;
}

} // namespace axiom
