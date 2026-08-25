#include "bucket_metadata.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#include <unistd.h>
#include <zstd.h>

namespace {

axiom::ChunkEntry EmptyChunk(uint64_t begin, uint64_t end) {
    axiom::ChunkEntry chunk;
    chunk.start_page_index = begin;
    chunk.end_page_index = end;
    const uint8_t empty = 0;
    chunk.compressed_data.resize(ZSTD_compressBound(0));
    const size_t compressed = ZSTD_compress(
        chunk.compressed_data.data(), chunk.compressed_data.size(),
        &empty, 0, 1);
    if (ZSTD_isError(compressed)) return {};
    chunk.compressed_data.resize(compressed);
    chunk.compressed_size = compressed;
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
        std::cerr << "could not construct empty separator frame\n";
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

    // Publication caches the derived physical extent. Progressive snapshots
    // copy and extend metadata, so republishing must recompute rather than
    // retaining the copied value.
    metadata.CacheNumPagesForPublication();
    metadata.chunks.front().readable_end_page_index = 3;
    metadata.CacheNumPagesForPublication();
    if (metadata.num_pages() != 3) {
        std::cerr << "republished page extent retained a stale cached value\n";
        return 1;
    }
    metadata.chunks.front().readable_end_page_index = 2;
    metadata.CacheNumPagesForPublication();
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

    std::cout << "bucket metadata continuation extent test passed\n";
    return 0;
}
