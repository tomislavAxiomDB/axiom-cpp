#include "bucket_metadata.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include <unistd.h>
namespace {

axiom::ChunkEntry EmptyChunk(uint64_t begin, uint64_t end) {
    axiom::ChunkEntry chunk;
    chunk.start_page_index = begin;
    chunk.end_page_index = end;
    if (!axiom::BuildFenceBlob(nullptr, 0, 0, 1, true,
                               &chunk.compressed_data)) {
        return {};
    }
    return chunk;
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-metadata-read-extent-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{data_dir};

    std::error_code ec;
    std::filesystem::create_directories(data_dir, ec);
    if (ec) {
        std::cerr << "cannot create test directory: " << ec.message() << '\n';
        return 1;
    }
    // Run-metadata load verifies every named SST exists. Its contents are not
    // consulted by this metadata-only boundary test.
    std::ofstream(data_dir / "bucket-7-0000.sst", std::ios::binary).put('\0');

    axiom::BucketMetadata metadata;
    metadata.bucket_id = "bucket-7";
    metadata.bucket_number = 7;
    metadata.sstable_ids = {0};
    metadata.valid_pages_bitmap = {0x03};
    metadata.chunks.push_back(EmptyChunk(0, 1));
    if (metadata.chunks.front().compressed_data.empty()) {
        std::cerr << "could not construct empty restart fence\n";
        return 1;
    }
    // Page 0 contains a key whose value continues onto durable page 1. Page 1
    // is intentionally outside the published fence chunk: lookups may read it
    // only after beginning that record on page 0.
    metadata.chunks.front().readable_end_page_index = 2;
    metadata.published_key_ranges.push_back({{0x10}, {0x20}});

    const std::vector<uint8_t> key{0x18};
    if (metadata.fence_pages() != 1 || metadata.num_pages() != 2 ||
        metadata.fence_page_limit(0) != 1 ||
        metadata.readable_page_limit(0) != 2 ||
        metadata.find_candidate_page(key) != 0) {
        std::cerr << "in-memory fence/read extents are not independent\n";
        return 1;
    }

    // Publication caches both extents with NO per-chunk/payload allocation.
    // A held immutable reader keeps the old limits while a copy is extended,
    // published and queried on another thread.
    const auto before_cache = axiom::GetBucketMetadataHeapStats();
    metadata.CacheNumPagesForPublication();
    const auto after_cache = axiom::GetBucketMetadataHeapStats();
    if (before_cache.current_requested_bytes != after_cache.current_requested_bytes ||
        before_cache.current_allocations != after_cache.current_allocations ||
        before_cache.current_fence_images != after_cache.current_fence_images) {
        std::cerr << "caching page limits allocated fence storage\n";
        return 1;
    }
    const auto old_reader = std::make_shared<const axiom::BucketMetadata>(metadata);
    metadata.chunks.front().end_page_index = 3;
    metadata.chunks.front().readable_end_page_index = 4;
    // On a mutable copy the published scalar values remain unchanged until
    // explicitly refreshed. This also catches accidentally reinstating the
    // per-query chunk walk. Production never publishes the unrefreshed copy.
    if (metadata.fence_pages() != 1 || metadata.num_pages() != 2) {
        std::cerr << "published extent queries traversed mutable chunk data\n";
        return 1;
    }
    metadata.CacheNumPagesForPublication();
    if (metadata.fence_pages() != 3 || metadata.num_pages() != 4) {
        std::cerr << "republished page extent retained a stale cached value\n";
        return 1;
    }
    bool old_reader_ok = false;
    std::thread reader([&] {
        old_reader_ok = old_reader->fence_pages() == 1 &&
                        old_reader->num_pages() == 2;
    });
    reader.join();
    if (!old_reader_ok) {
        std::cerr << "replacement changed an older reader's page limits\n";
        return 1;
    }
    // Shrinking a previously cached copy must refresh both limits as well.
    metadata.chunks.front().end_page_index = 1;
    metadata.chunks.front().readable_end_page_index = 2;
    metadata.CacheNumPagesForPublication();
    if (metadata.fence_pages() != 1 || metadata.num_pages() != 2) {
        std::cerr << "shrinking page extent retained stale limits\n";
        return 1;
    }
    if (ec = metadata.save_runmeta_atomic(data_dir.string()); ec) {
        std::cerr << "save_runmeta_atomic failed: " << ec.message() << '\n';
        return 1;
    }

    axiom::BucketMetadata loaded;
    if (ec = loaded.load_from_disk(data_dir.string(), "bucket-7"); ec) {
        std::cerr << "run-metadata reload failed: " << ec.message() << '\n';
        return 1;
    }
    if (loaded.chunks.front().readable_end_page_index != 2 ||
        loaded.fence_pages() != 1 || loaded.fence_page_limit(0) != 1 ||
        loaded.readable_page_limit(0) != 2 ||
        loaded.num_pages() != 2 || loaded.find_candidate_page(key) != 0) {
        std::cerr << "durable fence/read extent round trip changed semantics\n";
        return 1;
    }
    loaded.CacheNumPagesForPublication();
    if (loaded.fence_pages() != 1 || loaded.num_pages() != 2 || loaded.data_pages() != 2) {
        std::cerr << "recovery publication changed fence/readable limits\n";
        return 1;
    }

    // Unpublished, legacy, empty, and no-fence continuation images retain the
    // exact semantics. Zero cannot accidentally validate stale copied limits.
    axiom::BucketMetadata legacy;
    legacy.fence_pointers_raw.resize(3 * legacy.entry_size());
    legacy.CacheNumPagesForPublication();
    if (legacy.fence_pages() != 3 || legacy.num_pages() != 3 || legacy.data_pages() != 3) return 1;
    legacy.fence_pointers_raw.clear();
    legacy.CacheNumPagesForPublication();
    if (legacy.fence_pages() != 0 || legacy.num_pages() != 0 || legacy.data_pages() != 0) return 1;
    axiom::BucketMetadata continuation;
    continuation.chunks.push_back(EmptyChunk(0, 0));
    continuation.chunks.front().readable_end_page_index = 2;
    continuation.CacheNumPagesForPublication();
    if (continuation.fence_pages() != 0 || continuation.num_pages() != 2 || continuation.data_pages() != 2)
        return 1;

    // Overlapping continuation extents count once; sparse ordinal SST slots
    // count only their populated payload, never virtual holes.
    axiom::BucketMetadata sparse;
    sparse.chunks.push_back(EmptyChunk(0, 2));
    sparse.chunks.back().readable_end_page_index = 4;
    sparse.chunks.push_back(EmptyChunk(2, 6));
    sparse.chunks.push_back(EmptyChunk(32768, 32771));
    sparse.chunks.back().readable_end_page_index = 32773;
    sparse.CacheNumPagesForPublication();
    if (sparse.num_pages() != 32773 || sparse.data_pages() != 11) return 1;
    sparse.chunks.erase(sparse.chunks.begin());
    sparse.CacheNumPagesForPublication();
    if (sparse.data_pages() != 9 || old_reader->data_pages() != 2) return 1;

    std::cout << "bucket metadata continuation extent test passed; metadata_bytes="
              << sizeof(axiom::BucketMetadata) << " chunk_bytes="
              << sizeof(axiom::ChunkEntry) << '\n';
    return 0;
}
