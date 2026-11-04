// Database::ApproximateDiskBytes: on-disk size of a key range, from published
// run metadata. Kept in its own translation unit: as part of database.cpp its
// byte-range comparisons changed GCC's inlining of std::lexicographical_compare
// for the read path (ResolveReadLeases, GetOnce) in the release build.
#include "database.h"
#include "record_page.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace axiom {

uint64_t Database::ApproximateDiskBytes(const std::vector<uint8_t>& begin,
                                        const std::vector<uint8_t>& end) const {
    using Key = std::vector<uint8_t>;
    const auto less = [](const auto& a, const auto& b) {
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
    };
    // Pages of one run from `from`'s page up to `to`'s page, exclusive, as
    // RocksDB's offset-based estimate does: a range inside one page, or before
    // a run's first key (which also maps to page 0), counts nothing, and a
    // large range under-counts by `to`'s page. Page numbers span a run's files
    // with unused gaps between them, so only pages inside chunk data regions
    // (record starts and their continuations) are counted.
    const auto run_pages = [](const BucketMetadata& md, const Key& from, const Key& to) -> uint64_t {
        const size_t total = md.num_pages();
        if (total == 0) return 0;
        // SIZE_MAX: the key orders before the run's first record.
        const size_t first = md.find_candidate_page(from);
        const size_t last = md.find_candidate_page(to);
        if (last == SIZE_MAX) return 0;
        const uint64_t lo = first == SIZE_MAX ? 0 : first;
        const uint64_t hi = std::min<uint64_t>(last, total);
        if (hi <= lo) return 0;
        uint64_t pages = 0;
        if (md.chunks.empty()) {
            for (uint64_t page = lo; page < hi; ++page) pages += md.is_page_valid(page);
            return pages;
        }
        for (const ChunkEntry& chunk : md.chunks) {
            const uint64_t data_end = std::max(chunk.end_page_index, chunk.readable_end_page_index);
            const uint64_t a = std::max(lo, chunk.start_page_index), b = std::min(hi, data_end);
            if (b > a) pages += b - a;
        }
        return pages;
    };
    // An in-flight merge publishes its output for readers while its inputs are
    // still published. Reads (ResolveReadLeases) use the output only inside its
    // published_key_ranges (none listed = complete) and the inputs elsewhere;
    // count each byte the same way, once. Inputs shrink as the output takes
    // over, so neither "skip the output" nor "skip the inputs" is right for the
    // whole merge (measured 2026-11-04: half-range estimates of 3,231,744 B
    // and 528,384 B where the settled layout gives 2,154,496 B).
    // Lock order is the normal claim -> metadata order. Published metadata is
    // immutable and reference counted: copy under the locks, search outside.
    std::vector<std::pair<uint16_t, std::shared_ptr<const BucketMetadata>>> runs;
    std::unordered_map<uint16_t, std::shared_ptr<const BucketMetadata>> owner_of_input;
    {
        std::lock_guard<std::mutex> claim(compacting_mutex_);
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        runs.reserve(bucket_metadata_.size());
        for (const auto& [id, md] : bucket_metadata_) runs.emplace_back(id, md);
        for (const uint16_t output : read_pending_merge_) {
            const auto published = bucket_metadata_.find(output);
            const auto inputs = pending_merge_outputs_.find(output);
            if (published == bucket_metadata_.end() || !published->second ||
                inputs == pending_merge_outputs_.end()) continue;
            for (const uint16_t input : inputs->second)
                if (input != output) owner_of_input[input] = published->second;
        }
    }
    // The first key after an inclusive interval end.
    const auto after = [](const BucketMetadataBytes& last) {
        Key next(last.begin(), last.end());
        next.push_back(0);
        return next;
    };
    uint64_t pages = 0;
    for (const auto& [id, md] : runs) {
        if (!md) continue;
        if (const auto owner = owner_of_input.find(id); owner != owner_of_input.end()) {
            // A merge input: only the keys its output does not yet serve.
            const auto& covered = owner->second->published_key_ranges;
            if (covered.empty()) continue;
            Key cursor = begin;
            for (const auto& [first, last] : covered) {
                const Key gap_end = less(end, first) ? end : Key(first.begin(), first.end());
                if (less(cursor, gap_end)) pages += run_pages(*md, cursor, gap_end);
                const Key next = after(last);
                if (less(cursor, next)) cursor = next;
                if (!less(cursor, end)) break;
            }
            if (less(cursor, end)) pages += run_pages(*md, cursor, end);
            continue;
        }
        const auto& served = md->published_key_ranges;
        if (served.empty()) {
            pages += run_pages(*md, begin, end);
            continue;
        }
        // A partial merge output: only its published intervals.
        for (const auto& [first, last] : served) {
            const Key lo = less(first, begin) ? begin : Key(first.begin(), first.end());
            const Key next = after(last);
            const Key hi = less(end, next) ? end : next;
            if (less(lo, hi)) pages += run_pages(*md, lo, hi);
        }
    }
    return pages * kRecordPageBytes;
}

}  // namespace axiom
