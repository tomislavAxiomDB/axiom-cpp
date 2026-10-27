#pragma once

#include "bucket_metadata.h"
#include "record_page.h"

namespace axiom {

// Read(page, require_valid) returns the current page's bytes, or null on error.
// It may reuse one page buffer. On success that buffer again contains candidate.
// Ordinary pages perform exactly one read and no key decode. Only a typed
// continuation-group header requires comparing its first key and stepping back
// through the existing valid-page bitmap, including across chunk/SST boundaries.
template <typename Read>
bool RewindVersionGroup(const BucketMetadata& metadata, const uint8_t* key,
                        size_t key_size, size_t& candidate, Read&& read) {
    const size_t page_end = RecordPageEnd(metadata.page_format);
    const uint8_t* page = read(candidate, true);
    if (!page) return false;
    for (;;) {
        size_t offset = RecordPageOffset(page, metadata.record_format);
        if (offset < 2 || offset >= page_end) return false;
        if (!RecordPageContinuesGroup(page, metadata.record_format)) return true;
        size_t loaded = candidate;
        const auto byte = [&](uint8_t& value) {
            if (offset == page_end) {
                if (++loaded >= metadata.readable_page_limit(candidate)) return false;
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
        bool equal = length - 1 == key_size;
        for (size_t i = 0; equal && i < key_size; ++i) {
            uint8_t value;
            if (!byte(value)) return false;
            equal = value == key[i];
        }
        if (!equal) {
            if (loaded != candidate && !read(candidate, true)) return false;
            return true;
        }
        const size_t previous = metadata.previous_valid_page(candidate);
        if (previous == SIZE_MAX) return false;
        candidate = previous;
        page = read(candidate, true);
        if (!page) return false;
    }
}

} // namespace axiom
