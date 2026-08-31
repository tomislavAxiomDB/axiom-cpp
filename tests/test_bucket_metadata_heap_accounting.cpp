#include "bucket_metadata.h"

#include <cstdint>
#include <iostream>
#include <utility>

namespace {

uint64_t RequestedBytes(const axiom::BucketMetadata& metadata) {
    uint64_t bytes = metadata.fence_pointers_raw.capacity();
    bytes += metadata.valid_pages_bitmap.capacity();
    bytes += metadata.sstable_ids.capacity() * sizeof(uint64_t);
    bytes += metadata.chunks.capacity() * sizeof(axiom::ChunkEntry);
    for (const auto& chunk : metadata.chunks)
        bytes += chunk.compressed_data.capacity();
    bytes += metadata.chunk_separators.capacity() *
             sizeof(axiom::BucketMetadataBytes);
    for (const auto& separator : metadata.chunk_separators)
        bytes += separator.capacity();
    bytes += metadata.published_key_ranges.capacity() *
             sizeof(axiom::BucketMetadataRange);
    for (const auto& range : metadata.published_key_ranges) {
        bytes += range.first.capacity();
        bytes += range.second.capacity();
    }
    return bytes;
}

}  // namespace

int main() {
    const auto baseline = axiom::GetBucketMetadataHeapStats();
    uint64_t maximum_expected_requested = baseline.current_requested_bytes;

    {
        axiom::BucketMetadata metadata;
        metadata.fence_pointers_raw.resize(8193, 0x11);
        metadata.valid_pages_bitmap.resize(4097, 0x22);
        metadata.sstable_ids.resize(257, 7);
        metadata.chunks.resize(17);
        for (size_t i = 0; i < metadata.chunks.size(); ++i)
            metadata.chunks[i].compressed_data.resize(1000 + i * 17, 0x33);
        metadata.chunk_separators.resize(11);
        for (size_t i = 0; i < metadata.chunk_separators.size(); ++i)
            metadata.chunk_separators[i].resize(31 + i, 0x44);
        metadata.published_key_ranges.resize(5);
        for (size_t i = 0; i < metadata.published_key_ranges.size(); ++i) {
            metadata.published_key_ranges[i].first.resize(40 + i, 0x55);
            metadata.published_key_ranges[i].second.resize(50 + i, 0x66);
        }

        const auto one = axiom::GetBucketMetadataHeapStats();
        const uint64_t one_expected = baseline.current_requested_bytes +
                                      RequestedBytes(metadata);
        if (one.current_requested_bytes != one_expected ||
            one.current_usable_bytes < one.current_requested_bytes ||
            one.current_chunk_bytes < one.current_usable_bytes ||
            one.current_allocations <= baseline.current_allocations) {
            std::cerr << "single metadata footprint mismatch: expected="
                      << one_expected << " requested="
                      << one.current_requested_bytes << " usable="
                      << one.current_usable_bytes << " chunk="
                      << one.current_chunk_bytes << '\n';
            return 1;
        }
        maximum_expected_requested = one_expected;

        axiom::BucketMetadata copy = metadata;
        const auto two = axiom::GetBucketMetadataHeapStats();
        const uint64_t two_expected = baseline.current_requested_bytes +
                                      RequestedBytes(metadata) +
                                      RequestedBytes(copy);
        if (two.current_requested_bytes != two_expected ||
            two.current_allocations <= one.current_allocations) {
            std::cerr << "metadata copy was not fully attributed: expected="
                      << two_expected << " requested="
                      << two.current_requested_bytes << '\n';
            return 1;
        }
        maximum_expected_requested = two_expected;

        const auto before_move = axiom::GetBucketMetadataHeapStats();
        axiom::BucketMetadata moved = std::move(copy);
        const auto after_move = axiom::GetBucketMetadataHeapStats();
        if (after_move.current_requested_bytes !=
                before_move.current_requested_bytes ||
            after_move.current_usable_bytes != before_move.current_usable_bytes ||
            after_move.current_chunk_bytes != before_move.current_chunk_bytes ||
            after_move.current_allocations != before_move.current_allocations) {
            std::cerr << "metadata move changed the live allocation ledger\n";
            return 1;
        }
        (void)moved;
    }

    const auto final = axiom::GetBucketMetadataHeapStats();
    if (final.current_requested_bytes != baseline.current_requested_bytes ||
        final.current_usable_bytes != baseline.current_usable_bytes ||
        final.current_chunk_bytes != baseline.current_chunk_bytes ||
        final.current_allocations != baseline.current_allocations ||
        final.peak_requested_bytes < maximum_expected_requested ||
        final.allocation_calls - baseline.allocation_calls !=
            final.deallocation_calls - baseline.deallocation_calls) {
        std::cerr << "metadata allocation ledger did not return to baseline: "
                  << "requested=" << final.current_requested_bytes
                  << " baseline_requested=" << baseline.current_requested_bytes
                  << " allocations=" << final.current_allocations
                  << " baseline_allocations=" << baseline.current_allocations
                  << " alloc_calls=" << final.allocation_calls
                  << " dealloc_calls=" << final.deallocation_calls << '\n';
        return 1;
    }

    std::cout << "BucketMetadata heap accounting test passed\n";
    return 0;
}
