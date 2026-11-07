#include "bucket_metadata.h"
#include "metadata_sst_fixture.h"
#include "fence_restart.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <type_traits>
#include <vector>

#include <unistd.h>

namespace {

constexpr char kMagic[8] = {'A', 'X', 'R', 'M', 'E', 'T', 'A', '1'};
constexpr uint32_t kVersion = 4;

template <typename T>
void AppendScalar(std::vector<uint8_t>* bytes, T value) {
    static_assert(std::is_integral_v<T>);
    const size_t offset = bytes->size();
    bytes->resize(offset + sizeof(value));
    std::memcpy(bytes->data() + offset, &value, sizeof(value));
}

uint64_t Checksum(const uint8_t* data, size_t size) {
    uint64_t checksum = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < size; ++i) {
        checksum ^= data[i];
        checksum *= UINT64_C(1099511628211);
    }
    return checksum;
}

std::vector<uint8_t> ReferenceEncoding(
    const axiom::BucketMetadata& metadata, uint32_t version = kVersion) {
    std::vector<uint8_t> bytes;
    bytes.insert(bytes.end(), std::begin(kMagic), std::end(kMagic));
    AppendScalar<uint32_t>(&bytes, version);
    AppendScalar<uint32_t>(&bytes,
                           static_cast<uint32_t>(metadata.prefix_length));
    AppendScalar<uint8_t>(&bytes, metadata.leading_partial ? 1 : 0);
    for (unsigned i = 0; i < 7; ++i) AppendScalar<uint8_t>(&bytes, 0);
    AppendScalar<uint64_t>(&bytes, metadata.sstable_ids.size());
    AppendScalar<uint64_t>(&bytes, metadata.chunks.size());
    AppendScalar<uint64_t>(&bytes, metadata.chunk_separators.size());
    AppendScalar<uint64_t>(&bytes, metadata.valid_pages_bitmap.size());
    AppendScalar<uint64_t>(&bytes, metadata.published_key_ranges.size());
    for (uint64_t id : metadata.sstable_ids)
        AppendScalar<uint64_t>(&bytes, id);
    for (const axiom::ChunkEntry& chunk : metadata.chunks) {
        AppendScalar<uint64_t>(&bytes, chunk.start_page_index);
        AppendScalar<uint64_t>(&bytes, chunk.end_page_index);
        AppendScalar<uint64_t>(&bytes, chunk.readable_end_page_index);
        AppendScalar<uint32_t>(&bytes, chunk.num_separators);
        AppendScalar<uint64_t>(&bytes, chunk.compressed_data.size());
        bytes.insert(bytes.end(), chunk.compressed_data.begin(),
                     chunk.compressed_data.end());
    }
    for (const auto& separator : metadata.chunk_separators) {
        AppendScalar<uint64_t>(&bytes, separator.size());
        bytes.insert(bytes.end(), separator.begin(), separator.end());
    }
    for (const auto& range : metadata.published_key_ranges) {
        AppendScalar<uint64_t>(&bytes, range.first.size());
        bytes.insert(bytes.end(), range.first.begin(), range.first.end());
        AppendScalar<uint64_t>(&bytes, range.second.size());
        bytes.insert(bytes.end(), range.second.begin(), range.second.end());
    }
    bytes.insert(bytes.end(), metadata.valid_pages_bitmap.begin(),
                 metadata.valid_pages_bitmap.end());
    if (version >= 4) {
        AppendScalar<uint32_t>(&bytes, metadata.record_format);
        AppendScalar<uint64_t>(&bytes, metadata.record_base_seq);
        AppendScalar<uint64_t>(&bytes, metadata.record_max_seq);
        AppendScalar<uint32_t>(&bytes,
            metadata.has_point_deletions | (metadata.has_multi_versions << 1));
    }
    AppendScalar<uint64_t>(&bytes, Checksum(bytes.data(), bytes.size()));
    return bytes;
}

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const std::streamsize size = input.tellg();
    if (size < 0) return {};
    input.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!bytes.empty())
        input.read(reinterpret_cast<char*>(bytes.data()), size);
    return input ? bytes : std::vector<uint8_t>{};
}

bool SameChunk(const axiom::ChunkEntry& lhs,
               const axiom::ChunkEntry& rhs) {
    return lhs.start_page_index == rhs.start_page_index &&
           lhs.end_page_index == rhs.end_page_index &&
           lhs.readable_end_page_index == rhs.readable_end_page_index &&
           lhs.num_separators == rhs.num_separators &&
           lhs.compressed_data == rhs.compressed_data;
}

bool SameDurableFields(const axiom::BucketMetadata& lhs,
                       const axiom::BucketMetadata& rhs) {
    if (lhs.bucket_id != rhs.bucket_id ||
        lhs.bucket_number != rhs.bucket_number ||
        lhs.prefix_length != rhs.prefix_length ||
        lhs.leading_partial != rhs.leading_partial ||
        lhs.sstable_ids != rhs.sstable_ids ||
        lhs.chunk_separators != rhs.chunk_separators ||
        lhs.published_key_ranges != rhs.published_key_ranges ||
        lhs.valid_pages_bitmap != rhs.valid_pages_bitmap ||
        lhs.chunks.size() != rhs.chunks.size() ||
        lhs.record_format != rhs.record_format ||
        lhs.record_base_seq != rhs.record_base_seq ||
        lhs.record_max_seq != rhs.record_max_seq ||
        lhs.has_point_deletions != rhs.has_point_deletions ||
        lhs.has_multi_versions != rhs.has_multi_versions)
        return false;
    for (size_t i = 0; i < lhs.chunks.size(); ++i) {
        if (!SameChunk(lhs.chunks[i], rhs.chunks[i])) return false;
    }
    return true;
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-runmeta-streaming-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{data_dir};

    std::error_code ec;
    std::filesystem::create_directories(data_dir, ec);
    if (ec) {
        std::cerr << "cannot create temporary directory: " << ec.message()
                  << '\n';
        return 1;
    }
    WriteMetadataFixtureSst((data_dir / "bucket-23-0000.sst").string(), 16384);
    WriteMetadataFixtureSst((data_dir / "bucket-23-0001.sst").string(), 16384);

    std::vector<uint8_t> empty_fence;
    if (!axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &empty_fence)) {
        std::cerr << "cannot build restart fence\n";
        return 1;
    }

    axiom::BucketMetadata metadata;
    metadata.bucket_id = "bucket-23";
    metadata.bucket_number = 23;
    metadata.record_format = 2;
    metadata.record_base_seq = 123;
    metadata.record_max_seq = 99999;
    metadata.has_point_deletions = 1;
    metadata.has_multi_versions = 1;
    metadata.prefix_length = 2;
    metadata.leading_partial = true;
    metadata.sstable_ids = {0, 1};
    metadata.chunk_separators = {{0x40, 0x01}};
    metadata.published_key_ranges = {
        {{0x10}, {0x3f}}, {{0x40}, {0x7f}}};
    // Larger than the writer's bounded staging area. This field must stream
    // directly from the immutable metadata image rather than creating another
    // run-sized vector.
    metadata.valid_pages_bitmap.resize(20u << 20);
    for (size_t i = 0; i < metadata.valid_pages_bitmap.size(); ++i)
        metadata.valid_pages_bitmap[i] = static_cast<uint8_t>(i * 131u + 17u);
    for (uint64_t begin : {uint64_t{0}, uint64_t{16384}}) {
        axiom::ChunkEntry chunk;
        chunk.start_page_index = begin;
        chunk.end_page_index = begin + 16384;
        chunk.readable_end_page_index = chunk.end_page_index;
        chunk.compressed_data = empty_fence;
        metadata.chunks.push_back(std::move(chunk));
    }

    const std::vector<uint8_t> reference = ReferenceEncoding(metadata);
    if (ec = metadata.save_runmeta_atomic(data_dir.string()); ec) {
        std::cerr << "streaming save failed: " << ec.message() << '\n';
        return 1;
    }
    const std::filesystem::path path = data_dir / "bucket-23.rmeta";
    const std::vector<uint8_t> encoded = ReadFile(path);
    if (encoded != reference) {
        std::cerr << "streamed metadata differs from the v4 byte format: encoded="
                  << encoded.size() << " reference=" << reference.size()
                  << '\n';
        return 1;
    }
    if (std::filesystem::exists(path.string() + ".tmp")) {
        std::cerr << "successful publication left its temporary file\n";
        return 1;
    }

    axiom::BucketMetadata loaded;
    if (ec = loaded.load_from_disk(data_dir.string(), metadata.bucket_id); ec ||
        !SameDurableFields(metadata, loaded)) {
        std::cerr << "large metadata round trip failed: " << ec.message()
                  << '\n';
        return 1;
    }

    // A rejected replacement must leave the last committed image untouched.
    axiom::BucketMetadata invalid = metadata;
    invalid.chunks.front().compressed_data.clear();
    if (!(ec = invalid.save_runmeta_atomic(data_dir.string())) ||
        ReadFile(path) != reference) {
        std::cerr << "invalid replacement damaged the committed image\n";
        return 1;
    }

    // Recovery must continue rejecting both corruption and truncation after
    // checksum calculation moves from a post-build pass to the stream itself.
    std::vector<uint8_t> corrupt = reference;
    corrupt[corrupt.size() / 2] ^= 0x80;
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(corrupt.data()),
                     static_cast<std::streamsize>(corrupt.size()));
    }
    if (!(ec = loaded.load_from_disk(data_dir.string(), metadata.bucket_id))) {
        std::cerr << "recovery accepted checksum-corrupt metadata\n";
        return 1;
    }
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(reference.data()),
                     static_cast<std::streamsize>(reference.size() - 1));
    }
    if (!(ec = loaded.load_from_disk(data_dir.string(), metadata.bucket_id))) {
        std::cerr << "recovery accepted truncated metadata\n";
        return 1;
    }

    // The version bump must preserve reading historical v3 metadata, whose
    // records have implicit sequence/type and no appended codec fields.
    const auto legacy = ReferenceEncoding(metadata, 3);
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(legacy.data()), legacy.size());
    }
    metadata.record_format = 1;
    metadata.record_base_seq = metadata.record_max_seq = 0;
    metadata.has_point_deletions = 0;
    metadata.has_multi_versions = 0;
    if ((ec = loaded.load_from_disk(data_dir.string(), metadata.bucket_id)) ||
        !SameDurableFields(metadata, loaded)) {
        std::cerr << "legacy v3 metadata recovery failed: " << ec.message() << '\n';
        return 1;
    }

    std::cout << "streamed run metadata test passed: bytes="
              << reference.size() << '\n';
    return 0;
}
