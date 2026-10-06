#include "bucket_metadata.h"
#include "compaction.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <utility>

namespace {

uint64_t RequestedBytes(const axiom::BucketMetadata& metadata,
                        bool include_fence_storage = true) {
    uint64_t bytes = metadata.fence_pointers_raw.capacity();
    bytes += metadata.valid_pages_bitmap.capacity();
    bytes += metadata.sstable_ids.capacity() * sizeof(uint64_t);
    bytes += metadata.chunks.capacity() * sizeof(axiom::ChunkEntry);
    if (include_fence_storage) {
        for (const auto& chunk : metadata.chunks)
            bytes += chunk.compressed_data.tracked_requested_bytes();
    }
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

uint64_t FenceRequestedBytes(const axiom::BucketMetadata& metadata) {
    uint64_t bytes = 0;
    for (const auto& chunk : metadata.chunks)
        bytes += chunk.compressed_data.tracked_requested_bytes();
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
            (one.glibc_chunk_bytes_available ? one.current_chunk_bytes < one.current_usable_bytes
                                            : one.current_chunk_bytes != 0) ||
            one.current_allocations <= baseline.current_allocations ||
            one.current_fence_image_requested_bytes !=
                baseline.current_fence_image_requested_bytes +
                    FenceRequestedBytes(metadata) ||
            one.current_fence_images !=
                baseline.current_fence_images + metadata.chunks.size()) {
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
                                      RequestedBytes(copy, false);
        if (two.current_requested_bytes != two_expected ||
            two.current_allocations <= one.current_allocations) {
            std::cerr << "metadata copy accounting mismatch: expected="
                      << two_expected << " requested="
                      << two.current_requested_bytes << '\n';
            return 1;
        }
        for (size_t i = 0; i < metadata.chunks.size(); ++i) {
            if (metadata.chunks[i].compressed_data.storage_identity() !=
                copy.chunks[i].compressed_data.storage_identity()) {
                std::cerr << "metadata copy duplicated immutable fence payload\n";
                return 1;
            }
        }
        const auto& const_metadata =
            static_cast<const axiom::BucketMetadata&>(metadata);
        const uint8_t original_byte =
            const_metadata.chunks.front().compressed_data[0];
        copy.chunks.front().compressed_data[0] ^= 0xff;
        const auto detached = axiom::GetBucketMetadataHeapStats();
        const uint64_t detached_expected =
            two_expected + copy.chunks.front().compressed_data
                               .tracked_requested_bytes();
        if (copy.chunks.front().compressed_data.storage_identity() ==
                metadata.chunks.front().compressed_data.storage_identity() ||
            const_metadata.chunks.front().compressed_data[0] != original_byte ||
            detached.current_requested_bytes != detached_expected) {
            std::cerr << "fence payload copy-on-write accounting mismatch\n";
            return 1;
        }
        maximum_expected_requested = detached_expected;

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

    {
        // Progressive source retirement must retain only the live suffix,
        // and repeated trims are relative to the already-rebased image.
        axiom::BucketMetadata metadata;
        metadata.bucket_id = "bucket-19";
        metadata.bucket_number = 19;
        metadata.sstable_ids = {0, 1, 2};
        metadata.valid_pages_bitmap.resize(
            3 * (axiom::BucketMetadata::PAGES_PER_SSTABLE / 8), 0xff);
        for (size_t i = 0; i < 3; ++i) {
            axiom::ChunkEntry chunk;
            chunk.start_page_index =
                i * axiom::BucketMetadata::PAGES_PER_SSTABLE;
            chunk.end_page_index =
                (i + 1) * axiom::BucketMetadata::PAGES_PER_SSTABLE;
            chunk.compressed_data.resize(4096 + i, 0x70 + i);
            metadata.chunks.push_back(std::move(chunk));
            if (i != 0)
                metadata.chunk_separators.push_back({static_cast<uint8_t>(i)});
        }

        const void* second_fence =
            metadata.chunks[1].compressed_data.storage_identity();
        const void* third_fence =
            metadata.chunks[2].compressed_data.storage_identity();
        metadata.CacheNumPagesForPublication();
        const auto before_first = axiom::GetBucketMetadataHeapStats();
        auto first = metadata.trim_sstable_prefix(1);
        if (!first.has_value() || first->sstable_ids.size() != 2 ||
            first->chunks.size() != 2 ||
            first->chunks[0].start_page_index != 0 ||
            first->chunks[1].start_page_index !=
                axiom::BucketMetadata::PAGES_PER_SSTABLE ||
            first->chunks[0].compressed_data.storage_identity() != second_fence ||
            first->chunks[1].compressed_data.storage_identity() != third_fence ||
            first->num_pages() !=
                2 * axiom::BucketMetadata::PAGES_PER_SSTABLE ||
            first->fence_pages() !=
                2 * axiom::BucketMetadata::PAGES_PER_SSTABLE) {
            std::cerr << "first progressive metadata trim is not a rebased suffix\n";
            return 1;
        }
        metadata = std::move(*first);
        const auto after_first = axiom::GetBucketMetadataHeapStats();
        if (after_first.current_fence_images + 1 !=
                before_first.current_fence_images ||
            after_first.current_requested_bytes >=
                before_first.current_requested_bytes) {
            std::cerr << "first progressive trim retained prefix storage\n";
            return 1;
        }

        auto second = metadata.trim_sstable_prefix(1);
        if (!second.has_value() || second->sstable_ids.size() != 1 ||
            second->chunks.size() != 1 ||
            second->chunks[0].start_page_index != 0 ||
            second->chunks[0].compressed_data.storage_identity() != third_fence ||
            second->num_pages() !=
                axiom::BucketMetadata::PAGES_PER_SSTABLE ||
            second->fence_pages() !=
                axiom::BucketMetadata::PAGES_PER_SSTABLE) {
            std::cerr << "second progressive metadata trim is not relative\n";
            return 1;
        }
        metadata = std::move(*second);
        const auto after_second = axiom::GetBucketMetadataHeapStats();
        if (after_second.current_fence_images + 1 !=
                after_first.current_fence_images ||
            after_second.current_requested_bytes >=
                after_first.current_requested_bytes) {
            std::cerr << "second progressive trim retained prefix storage\n";
            return 1;
        }

        // Publication and compaction-local frontier tracking must share this
        // single suffix image. Adding shared owners must not allocate another
        // run-sized set of vectors or fence storage.
        auto shared_suffix = std::allocate_shared<axiom::BucketMetadata>(
            axiom::BucketMetadataAllocator<axiom::BucketMetadata>{},
            std::move(metadata));
        const auto after_shared_object = axiom::GetBucketMetadataHeapStats();
        axiom::CompactionFragmentCommit commit;
        commit.sources.push_back(shared_suffix);
        std::shared_ptr<const axiom::BucketMetadata> local_suffix =
            shared_suffix;
        const auto after_shared_owners = axiom::GetBucketMetadataHeapStats();
        if (commit.sources.front().get() != local_suffix.get() ||
            after_shared_owners.current_requested_bytes !=
                after_shared_object.current_requested_bytes ||
            after_shared_owners.current_fence_image_requested_bytes !=
                after_shared_object.current_fence_image_requested_bytes ||
            after_shared_owners.current_fence_images !=
                after_shared_object.current_fence_images) {
            std::cerr << "progressive suffix ownership duplicated metadata\n";
            return 1;
        }
    }

    const auto final = axiom::GetBucketMetadataHeapStats();
    if (final.current_requested_bytes != baseline.current_requested_bytes ||
        final.current_usable_bytes != baseline.current_usable_bytes ||
        final.current_chunk_bytes != baseline.current_chunk_bytes ||
        final.current_allocations != baseline.current_allocations ||
        final.current_fence_image_requested_bytes !=
            baseline.current_fence_image_requested_bytes ||
        final.current_fence_image_usable_bytes !=
            baseline.current_fence_image_usable_bytes ||
        final.current_fence_image_chunk_bytes !=
            baseline.current_fence_image_chunk_bytes ||
        final.current_fence_images != baseline.current_fence_images ||
        final.peak_requested_bytes < maximum_expected_requested ||
        final.allocation_calls - baseline.allocation_calls !=
            final.deallocation_calls - baseline.deallocation_calls ||
        final.fence_image_allocation_calls -
                baseline.fence_image_allocation_calls !=
            final.fence_image_deallocation_calls -
                baseline.fence_image_deallocation_calls) {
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
