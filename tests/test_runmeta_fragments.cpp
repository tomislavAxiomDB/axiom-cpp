#include "bucket_metadata.h"
#include "fence_restart.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

#include <unistd.h>

namespace {

std::filesystem::path SstablePath(const std::filesystem::path& directory,
                                  uint64_t id) {
    std::ostringstream name;
    name << "bucket-9-" << std::hex << std::setfill('0') << std::setw(4)
         << id << ".sst";
    return directory / name.str();
}

axiom::BucketMetadata MakeFragment(
    uint64_t sstable_id,
    uint64_t pages,
    uint8_t valid_bits,
    uint8_t first_key,
    uint8_t last_key,
    const std::vector<uint8_t>& fence) {
    axiom::BucketMetadata metadata;
    metadata.bucket_id = "bucket-9";
    metadata.bucket_number = 9;
    metadata.prefix_length = 2;
    metadata.sstable_ids = {sstable_id};
    metadata.valid_pages_bitmap = {valid_bits};
    metadata.published_key_ranges.push_back(
        {{first_key}, {last_key}});
    axiom::ChunkEntry chunk;
    chunk.start_page_index = 0;
    chunk.end_page_index = pages;
    chunk.readable_end_page_index = pages;
    chunk.compressed_data = fence;
    metadata.chunks.push_back(std::move(chunk));
    return metadata;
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

bool WriteFile(const std::filesystem::path& path,
               const std::vector<uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(output);
}

bool ExpectSinglePart(const axiom::BucketMetadata& metadata,
                      uint64_t id,
                      uint64_t pages,
                      uint8_t first_key,
                      uint8_t last_key) {
    return metadata.sstable_ids == std::vector<uint64_t>{id} &&
           metadata.chunks.size() == 1 &&
           metadata.chunks.front().start_page_index == 0 &&
           metadata.chunks.front().end_page_index == pages &&
           metadata.published_key_ranges.size() == 1 &&
           metadata.published_key_ranges.front().first ==
               std::vector<uint8_t>{first_key} &&
           metadata.published_key_ranges.front().second ==
               std::vector<uint8_t>{last_key};
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-runmeta-fragments-" + std::to_string(::getpid()));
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
    for (uint64_t id : {UINT64_C(0), UINT64_C(64), UINT64_C(128)})
        std::ofstream(SstablePath(data_dir, id), std::ios::binary).put('\0');

    std::vector<uint8_t> fence;
    if (!axiom::BuildFenceBlob(nullptr, 0, 0, 1, true, &fence)) {
        std::cerr << "cannot build restart fence\n";
        return 1;
    }
    axiom::BucketMetadata part0 =
        MakeFragment(0, 2, 0x03, 0x10, 0x2f, fence);
    axiom::BucketMetadata part1 =
        MakeFragment(64, 2, 0x03, 0x80, 0x9f, fence);
    axiom::BucketMetadata orphan =
        MakeFragment(128, 1, 0x01, 0xc0, 0xdf, fence);

    // A later key-range can finish first. Its physical id block is irrelevant
    // to its logical slot position when it is the only committed fragment.
    if ((ec = part1.save_runmeta_fragment_atomic(data_dir.string(), 1)) ||
        (ec = orphan.save_runmeta_fragment_atomic(data_dir.string(), 2)) ||
        (ec = axiom::BucketMetadata::save_runmeta_manifest_atomic(
             data_dir.string(), "bucket-9", {1}))) {
        std::cerr << "initial fragment publication failed: " << ec.message()
                  << '\n';
        return 1;
    }
    axiom::BucketMetadata loaded;
    if ((ec = loaded.load_from_disk(data_dir.string(), "bucket-9")) ||
        !ExpectSinglePart(loaded, 64, 2, 0x80, 0x9f)) {
        std::cerr << "out-of-order single-fragment recovery failed: "
                  << ec.message() << '\n';
        return 1;
    }

    // Publishing the earlier partition changes the later partition's logical
    // slot without rewriting its durable image. The unlisted orphan remains
    // invisible.
    if ((ec = part0.save_runmeta_fragment_atomic(data_dir.string(), 0)) ||
        (ec = axiom::BucketMetadata::save_runmeta_manifest_atomic(
             data_dir.string(), "bucket-9", {0, 1})) ||
        (ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "two-fragment publication failed: " << ec.message()
                  << '\n';
        return 1;
    }
    if (loaded.sstable_ids != std::vector<uint64_t>({0, 64}) ||
        loaded.chunks.size() != 2 ||
        loaded.chunks[0].start_page_index != 0 ||
        loaded.chunks[0].end_page_index != 2 ||
        loaded.chunks[1].start_page_index != 16384 ||
        loaded.chunks[1].end_page_index != 16386 ||
        loaded.chunk_separators !=
            std::vector<std::vector<uint8_t>>{{0x80}} ||
        loaded.published_key_ranges.size() != 2 ||
        loaded.valid_pages_bitmap.size() != 2049 ||
        loaded.valid_pages_bitmap.front() != 0x03 ||
        loaded.valid_pages_bitmap.back() != 0x03) {
        std::cerr << "fragment reconstruction changed union geometry\n";
        return 1;
    }

    // An already manifested partition advances by atomically replacing only
    // its own image; no manifest rewrite is required.
    part1 = MakeFragment(64, 3, 0x07, 0x80, 0xaf, fence);
    if ((ec = part1.save_runmeta_fragment_atomic(data_dir.string(), 1)) ||
        (ec = loaded.load_from_disk(data_dir.string(), "bucket-9")) ||
        loaded.chunks[1].end_page_index != 16387 ||
        loaded.valid_pages_bitmap.back() != 0x07 ||
        loaded.published_key_ranges.back().second !=
            std::vector<uint8_t>{0xaf}) {
        std::cerr << "monotonic fragment replacement failed: " << ec.message()
                  << '\n';
        return 1;
    }

    const std::filesystem::path manifest = data_dir / "bucket-9.rmanifest";
    const std::filesystem::path fragment1 = data_dir / "bucket-9.rfrag-1";
    const std::vector<uint8_t> manifest_bytes = ReadFile(manifest);
    const std::vector<uint8_t> fragment_bytes = ReadFile(fragment1);
    if (manifest_bytes.empty() || fragment_bytes.empty()) {
        std::cerr << "could not capture durable fragment images\n";
        return 1;
    }

    std::vector<uint8_t> damaged = fragment_bytes;
    damaged[damaged.size() / 2] ^= 0x80;
    if (!WriteFile(fragment1, damaged) ||
        !(ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "recovery accepted a corrupt fragment\n";
        return 1;
    }
    if ((ec = part1.save_runmeta_fragment_atomic(data_dir.string(), 1))) {
        std::cerr << "could not restore fragment: " << ec.message() << '\n';
        return 1;
    }

    damaged = manifest_bytes;
    damaged.back() ^= 0x01;
    if (!WriteFile(manifest, damaged) ||
        !(ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "recovery accepted a corrupt manifest\n";
        return 1;
    }
    damaged = manifest_bytes;
    damaged.pop_back();
    if (!WriteFile(manifest, damaged) ||
        !(ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "recovery accepted a truncated manifest\n";
        return 1;
    }
    if ((ec = axiom::BucketMetadata::save_runmeta_manifest_atomic(
             data_dir.string(), "bucket-9", {0, 1}))) {
        std::cerr << "could not restore manifest: " << ec.message() << '\n';
        return 1;
    }
    const std::vector<uint8_t> committed_manifest = ReadFile(manifest);
    if (!(ec = axiom::BucketMetadata::save_runmeta_manifest_atomic(
              data_dir.string(), "bucket-9", {1, 0})) ||
        ReadFile(manifest) != committed_manifest) {
        std::cerr << "invalid manifest replacement damaged committed state\n";
        return 1;
    }

    if ((ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "could not load union before terminal publication: "
                  << ec.message() << '\n';
        return 1;
    }
    axiom::BucketMetadata terminal = loaded;
    terminal.published_key_ranges.clear();
    if ((ec = terminal.save_runmeta_atomic(data_dir.string()))) {
        std::cerr << "terminal metadata publication failed: " << ec.message()
                  << '\n';
        return 1;
    }
    damaged = committed_manifest;
    damaged.front() ^= 0x20;
    if (!WriteFile(manifest, damaged) ||
        (ec = loaded.load_from_disk(data_dir.string(), "bucket-9")) ||
        !loaded.published_key_ranges.empty()) {
        std::cerr << "terminal rmeta did not supersede fragment state: "
                  << ec.message() << '\n';
        return 1;
    }
    if ((ec = axiom::BucketMetadata::remove_runmeta_fragments(
             data_dir.string(), "bucket-9")) ||
        std::filesystem::exists(manifest) ||
        std::filesystem::exists(data_dir / "bucket-9.rfrag-0") ||
        std::filesystem::exists(fragment1) ||
        std::filesystem::exists(data_dir / "bucket-9.rfrag-2") ||
        !std::filesystem::exists(data_dir / "bucket-9.rmeta") ||
        (ec = loaded.load_from_disk(data_dir.string(), "bucket-9"))) {
        std::cerr << "terminal fragment cleanup failed: " << ec.message()
                  << '\n';
        return 1;
    }

    std::cout << "fragmented run metadata recovery test passed\n";
    return 0;
}
