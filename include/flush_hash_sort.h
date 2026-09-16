#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace axiom::detail {

// Stable byte passes over two disjoint spans. The caller selects the final
// span, including the odd-pass case; no third array or retained workspace.
inline void FlushHashBytePasses(uint64_t* source, uint64_t* scratch,
                                size_t count, unsigned bytes,
                                uint64_t* output) {
    if (count == 0) return;
    if (count == 1) {
        *output = *source;
        return;
    }
    uint64_t* destination = scratch;
    for (unsigned shift = 0; shift < bytes * 8; shift += 8) {
        size_t offsets[256] = {};
        for (size_t i = 0; i < count; ++i)
            ++offsets[(source[i] >> shift) & 255u];
        size_t sum = 0;
        for (size_t& offset : offsets) {
            const size_t population = offset;
            offset = sum;
            sum += population;
        }
        for (size_t i = 0; i < count; ++i)
            destination[offsets[(source[i] >> shift) & 255u]++] = source[i];
        std::swap(source, destination);
    }
    if (source != output)
        std::memcpy(output, source, count * sizeof(uint64_t));
}

// Same full uint64_t ordering as the original eight whole-array LSD passes.
// A stable most-significant-byte distribution first puts large random flush
// batches into cache-sized spans. Finish each span before visiting the next,
// instead of streaming the entire multi-MiB array eight times. This is NOT a
// prefix-only sort: every varying lower byte is still ordered, including
// batches observed across a concurrent TRL geometry change.
//
// scratch is the EXISTING count-word auxiliary array, disjoint from values.
// Fixed stack workspace is two 256-word tables plus the one pass's table;
// no recursion, allocation, worker, lock, geometry pin, or extra record copy.
inline void SortFlushHashes(uint64_t* values, uint64_t* scratch, size_t count) {
    if (count < 2) return;
    uint64_t varying = 0;
    const uint64_t first = values[0];
    for (size_t i = 1; i < count; ++i) varying |= values[i] ^ first;
    if (varying == 0) return;
    // Leading constant bytes never distinguish two hashes. Unlike a sampled
    // shortcut, the exact OR of all differences proves they can be skipped.
    const unsigned bytes = (64u - static_cast<unsigned>(__builtin_clzll(varying))
                            + 7u) / 8u;
    if (count < 65536 || bytes == 1) {
        FlushHashBytePasses(values, scratch, count, bytes, values);
        return;
    }

    const unsigned shift = (bytes - 1) * 8;
    size_t ends[256] = {};
    size_t next[256];
    for (size_t i = 0; i < count; ++i)
        ++ends[(values[i] >> shift) & 255u];
    size_t sum = 0;
    for (size_t bucket = 0; bucket < 256; ++bucket) {
        next[bucket] = sum;
        sum += ends[bucket];
        ends[bucket] = sum;
    }
    for (size_t i = 0; i < count; ++i)
        scratch[next[(values[i] >> shift) & 255u]++] = values[i];
    size_t begin = 0;
    for (size_t bucket = 0; bucket < 256; ++bucket) {
        FlushHashBytePasses(scratch + begin, values + begin,
                            ends[bucket] - begin, bytes - 1, values + begin);
        begin = ends[bucket];
    }
}

}  // namespace axiom::detail
