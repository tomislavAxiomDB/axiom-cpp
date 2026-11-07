#include "bucket_metadata.h"
#include "fence_restart.h"
#include "storage_io.h"
#include "metadata_sst_fixture.h"

#include <cstdint>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <unistd.h>
#include <sys/stat.h>

namespace {
bool capture_syncs = false;
bool fail_directory_sync = false;
bool fail_file_sync = false;
uint64_t directory_syncs = 0;
uint64_t file_syncs = 0;
}

extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    if (capture_syncs) {
        struct stat st {};
        if (::fstat(fd, &st) != 0) return -1;
        if (S_ISDIR(st.st_mode)) {
            ++directory_syncs;
            if (fail_directory_sync) {
                errno = EIO;
                return -1;
            }
        } else {
            ++file_syncs;
            if (fail_file_sync) {
                errno = EIO;
                return -1;
            }
        }
    }
    return __real_fsync(fd);
}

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
    axiom::storage::ifstream input(path, std::ios::binary | std::ios::ate);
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
    axiom::storage::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.flush();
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

void CheckFragmentPrefixIsolation(const std::filesystem::path& temporary,
                                  const std::vector<uint8_t>& fence) {
    namespace io = axiom::storage;
    auto require = [](bool good, const char* reason) {
        if (!good) throw std::runtime_error(reason);
    };
    for (const bool pooled : {false, true}) {
        const auto root = temporary / (pooled ? "prefix-pool" : "prefix-native");
        io::Options options;
        if (pooled) {
            options = {io::Backend::PrewrittenFile,
                       (temporary / "prefix-pool.data").string()};
            io::CreatePrewrittenFile(options.path, 64u << 20);
        }
        auto mount = std::make_unique<io::Mount>(root.string(), options);
        io::fs::create_directories(root);
        require(io::fs::is_directory(root), "cannot create prefix fixture root");
        require(io::fs::create_directories(root / "nested") &&
                    io::fs::create_directories(root / "bucket-9.rfrag-directory"),
                "cannot create prefix fixture subdirectories");
        for (const auto* name : {"bucket-9-0000.sst", "bucket-9-0040.sst",
                                 "bucket-90-0000.sst", "bucket-9.rfrag",
                                 "bucket-9.rfragment-0", "bucket-9x.rfrag-0",
                                 "bucket-9.rmanifest.tmp", "nested/bucket-9.rfrag-0",
                                 "bucket-9.rfrag-directory/child"})
            require(WriteFile(root / name, {0x51, 0xa7}),
                    "cannot write prefix-isolation survivor");

        auto first = MakeFragment(0, 2, 0x03, 0x10, 0x2f, fence);
        auto second = MakeFragment(64, 3, 0x07, 0x80, 0xaf, fence);
        auto neighbor = MakeFragment(0, 1, 0x01, 0xc0, 0xdf, fence);
        neighbor.bucket_id = "bucket-90";
        neighbor.bucket_number = 90;
        WriteMetadataFixtureSst((root / "bucket-9-0000.sst").string(), 2);
        WriteMetadataFixtureSst((root / "bucket-9-0040.sst").string(), 3);
        WriteMetadataFixtureSst((root / "bucket-90-0000.sst").string(), 1);
        require(!neighbor.save_runmeta_fragment_atomic(root.string(), 0) &&
                    !axiom::BucketMetadata::save_runmeta_manifest_atomic(
                        root.string(), neighbor.bucket_id, {0}),
                "cannot publish neighboring run metadata");
        // Include a recoverable neighboring run, near-prefix regular files,
        // a matching directory, and matching names below direct children.
        std::vector<std::pair<std::filesystem::path, std::vector<uint8_t>>> survivors;
        for (const auto* name : {"bucket-9-0000.sst", "bucket-9-0040.sst",
                                 "bucket-90-0000.sst", "bucket-90.rmanifest",
                                 "bucket-90.rfrag-0", "bucket-9.rfrag",
                                 "bucket-9.rfragment-0", "bucket-9x.rfrag-0",
                                 "bucket-9.rmanifest.tmp", "nested/bucket-9.rfrag-0",
                                 "bucket-9.rfrag-directory/child"}) {
            auto bytes = ReadFile(root / name);
            require(!bytes.empty(), "cannot capture prefix-isolation survivor");
            survivors.emplace_back(root / name, std::move(bytes));
        }
        auto check_survivors = [&] {
            for (const auto& survivor : survivors)
                if (ReadFile(survivor.first) != survivor.second)
                    throw std::runtime_error(
                        "fragment prefix cleanup changed an unrelated file: " +
                        survivor.first.string());
            require(io::fs::is_directory(root / "bucket-9.rfrag-directory"),
                    "fragment cleanup removed a matching directory");
            axiom::BucketMetadata loaded_neighbor;
            require(!loaded_neighbor.load_from_disk(root.string(), "bucket-90") &&
                        ExpectSinglePart(loaded_neighbor, 0, 1, 0xc0, 0xdf),
                    "fragment cleanup broke neighboring run recovery");
        };
        auto check_removed = [&] {
            // Generic cleanup has always included unlisted fragments and
            // interrupted fragment temporaries sharing the exact prefix.
            for (const auto* name : {"bucket-9.rmanifest", "bucket-9.rfrag-0",
                                     "bucket-9.rfrag-12", "bucket-9.rfrag-99",
                                     "bucket-9.rfrag-12.tmp", "bucket-9.rfrag-"})
                require(!io::fs::exists(root / name),
                        "fragment cleanup missed a selected direct-child file");
        };
        auto check_terminal = [&] {
            axiom::BucketMetadata loaded;
            require(!loaded.load_from_disk(root.string(), "bucket-9") &&
                        loaded.sstable_ids == std::vector<uint64_t>({0, 64}) &&
                        loaded.published_key_ranges.empty() &&
                        loaded.chunks.size() == 2 &&
                        loaded.chunks[0].end_page_index == 2 &&
                        loaded.chunks[1].start_page_index == 16384 &&
                        loaded.chunks[1].end_page_index == 16387 &&
                        loaded.valid_pages_bitmap.size() == 2049 &&
                        loaded.valid_pages_bitmap.back() == 0x07,
                    "prefix cleanup changed authoritative terminal metadata");
        };
        for (const bool finalize : {false, true}) {
            require(!first.save_runmeta_fragment_atomic(root.string(), 0) &&
                        !second.save_runmeta_fragment_atomic(root.string(), 12) &&
                        !first.save_runmeta_fragment_atomic(root.string(), 99) &&
                        !axiom::BucketMetadata::save_runmeta_manifest_atomic(
                            root.string(), "bucket-9", {0, 12}) &&
                        // Manifest publication consumes its own .tmp name.
                        // Re-create this near-prefix survivor afterwards so
                        // the assertion measures cleanup, not publication.
                        WriteFile(root / "bucket-9.rmanifest.tmp", {0x51, 0xa7}) &&
                        WriteFile(root / "bucket-9.rfrag-12.tmp", {0xff}) &&
                        WriteFile(root / "bucket-9.rfrag-", {0xff}),
                    "cannot publish selected fragment fixture");
            check_survivors();
            axiom::BucketMetadata terminal;
            require(!terminal.load_from_disk(root.string(), "bucket-9") &&
                        terminal.sstable_ids == std::vector<uint64_t>({0, 64}) &&
                        terminal.published_key_ranges.size() == 2,
                    "fragment recovery included an unlisted prefix match");
            terminal.published_key_ranges.clear();
            if (finalize) {
                require(!terminal.finalize_runmeta_atomic(root.string()),
                        "terminal publication with prefix cleanup failed");
            } else {
                require(!terminal.save_runmeta_atomic(root.string()),
                        "cannot publish terminal image before generic cleanup");
                const auto before = ReadFile(root / "bucket-9.rmeta");
                require(!before.empty() &&
                            !axiom::BucketMetadata::remove_runmeta_fragments(
                                root.string(), "bucket-9") &&
                            ReadFile(root / "bucket-9.rmeta") == before,
                        "generic prefix cleanup changed the terminal image");
            }
            check_removed();
            check_survivors();
            check_terminal();
            require(!axiom::BucketMetadata::remove_runmeta_fragments(
                        root.string(), "bucket-9"),
                    "repeated prefix cleanup failed with only survivors left");
            if (!finalize)
                require(io::fs::remove(root / "bucket-9.rmeta"),
                        "cannot reset terminal fixture before finalization");
        }
        // A pool remount reconstructs its ordered names from the durable
        // catalog. Prefix isolation and terminal recovery must survive it.
        mount.reset();
        mount = std::make_unique<io::Mount>(root.string(), options);
        check_removed();
        check_survivors();
        check_terminal();
    }
}

void CheckEmptyFragments(const std::filesystem::path& temporary,
                         const std::vector<uint8_t>& fence) {
    auto require = [](bool good, const char* reason) {
        if (!good) throw std::runtime_error(reason);
    };
    // Leading, interior, trailing and entirely empty consumed ranges must
    // survive publication without inventing a record page or fence.
    for (unsigned live_mask = 0; live_mask < 8; ++live_mask) {
        const auto root = temporary / ("empty-fragments-" + std::to_string(live_mask));
        std::filesystem::create_directories(root);
        std::vector<std::vector<uint8_t>> expected_separators;
        size_t live_parts = 0;
        for (unsigned i = 0; i < 3; ++i) {
            WriteMetadataFixtureSst(SstablePath(root, i * 64).string(), 1);
            const uint8_t first = static_cast<uint8_t>(i * 64);
            auto part = MakeFragment(i * 64, 1, 1, first, first + 31, fence);
            part.record_format = 2;
            part.record_base_seq = 17;
            part.record_max_seq = 900;
            if ((live_mask & (1u << i)) == 0) {
                part.chunks.clear();
                part.valid_pages_bitmap = {0};
            } else {
                if (live_parts++ != 0) expected_separators.push_back({first});
            }
            require(!part.save_runmeta_fragment_atomic(root.string(), i),
                    "cannot persist empty fragment fixture");
        }
        require(!axiom::BucketMetadata::save_runmeta_manifest_atomic(
                    root.string(), "bucket-9", {0, 1, 2}),
                "cannot publish empty fragments");
        axiom::BucketMetadata loaded;
        require(!loaded.load_from_disk(root.string(), "bucket-9") &&
                    loaded.published_key_ranges.size() == 3 &&
                    loaded.chunks.size() == live_parts &&
                    loaded.chunk_separators == expected_separators &&
                    loaded.record_format == 2 && loaded.record_base_seq == 17 &&
                    loaded.record_max_seq == 900,
                "empty fragments changed coverage, fences or sequence bounds");
        loaded.published_key_ranges.clear();
        require(!loaded.finalize_runmeta_atomic(root.string()) &&
                    !loaded.load_from_disk(root.string(), "bucket-9") &&
                    loaded.chunks.size() == live_parts &&
                    loaded.chunk_separators == expected_separators,
                "terminal empty fragment round trip");
        if (live_mask == 0) {
            loaded.chunk_separators = {{0x11}};
            require(!loaded.save_runmeta_atomic(root.string()) &&
                        !!loaded.load_from_disk(root.string(), "bucket-9"),
                    "empty run accepted a separator without a record page");
        }
    }
}

}  // namespace

int main() {
    ::unsetenv("AXIOM_RUNMETA_PRUNE_SYNC");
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
        WriteMetadataFixtureSst(SstablePath(data_dir, id).string(), id == 128 ? 1 : 2);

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
    WriteMetadataFixtureSst(SstablePath(data_dir, 64).string(), 3);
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

    // Re-create fragment authority and fail each publication durability step.
    // A visible rename is not yet a durable commit: all fragments must remain.
    std::filesystem::remove(data_dir / "bucket-9.rmeta", ec);
    if (ec || !WriteFile(manifest, committed_manifest) ||
        (ec = part0.save_runmeta_fragment_atomic(data_dir.string(), 0)) ||
        (ec = part1.save_runmeta_fragment_atomic(data_dir.string(), 1))) {
        std::cerr << "cannot set up finalization regression\n";
        return 1;
    }
    for (const bool fail_file : {true, false}) {
        capture_syncs = true;
        fail_file_sync = fail_file;
        fail_directory_sync = !fail_file;
        ec = terminal.finalize_runmeta_atomic(data_dir.string());
        capture_syncs = false;
        fail_directory_sync = fail_file_sync = false;
        if (!ec || !std::filesystem::exists(manifest) ||
            !std::filesystem::exists(data_dir / "bucket-9.rfrag-0") ||
            !std::filesystem::exists(fragment1)) {
            std::cerr << "failed durable publication pruned recovery fragments\n";
            return 1;
        }
    }

    directory_syncs = file_syncs = 0;
    capture_syncs = true;
    ec = terminal.finalize_runmeta_atomic(data_dir.string());
    capture_syncs = false;
    if (ec || directory_syncs != 1 || file_syncs != 1 ||
        std::filesystem::exists(manifest) ||
        std::filesystem::exists(fragment1)) {
        std::cerr << "finalization barriers: file=" << file_syncs
                  << " directory=" << directory_syncs << " error="
                  << ec.message() << " (expected 1 file + 1 directory)\n";
        return 1;
    }

    // Model cleanup unlinks lost on a crash. Even an incomplete/corrupt old
    // manifest must not be consulted after durable terminal publication.
    for (unsigned mask = 0; mask < 8; ++mask) {
        for (const auto& path : {manifest, data_dir / "bucket-9.rfrag-0", fragment1})
            std::filesystem::remove(path, ec);
        damaged = committed_manifest;
        damaged.front() ^= 0x20;
        if (((mask & 1) && !WriteFile(manifest, damaged)) ||
            ((mask & 2) && !WriteFile(data_dir / "bucket-9.rfrag-0", fragment_bytes)) ||
            ((mask & 4) && !WriteFile(fragment1, std::vector<uint8_t>{0xff})) ||
            (ec = loaded.load_from_disk(data_dir.string(), "bucket-9")) ||
            !loaded.published_key_ranges.empty() ||
            loaded.sstable_ids != terminal.sstable_ids ||
            loaded.valid_pages_bitmap != terminal.valid_pages_bitmap ||
            loaded.chunks.size() != terminal.chunks.size() ||
            loaded.chunks.back().end_page_index != terminal.chunks.back().end_page_index) {
            std::cerr << "obsolete fragment resurrection changed recovery, mask="
                      << mask << " error=" << ec.message() << '\n';
            return 1;
        }
    }

    // Generic cleanup also serves rollback/source deletion: retain its barrier.
    directory_syncs = file_syncs = 0;
    capture_syncs = true;
    ec = axiom::BucketMetadata::remove_runmeta_fragments(data_dir.string(), "bucket-9");
    capture_syncs = false;
    if (ec || directory_syncs != 1) {
        std::cerr << "generic fragment cleanup lost its durability barrier\n";
        return 1;
    }

    // The same-binary comparison switch must reproduce exactly the old
    // extra cleanup sync, without changing the durable publication itself.
    if ((ec = part0.save_runmeta_fragment_atomic(data_dir.string(), 0)) ||
        (ec = axiom::BucketMetadata::save_runmeta_manifest_atomic(
             data_dir.string(), "bucket-9", {0})) ||
        ::setenv("AXIOM_RUNMETA_PRUNE_SYNC", "1", 1) != 0) {
        std::cerr << "cannot set up legacy cleanup comparison\n";
        return 1;
    }
    directory_syncs = file_syncs = 0;
    capture_syncs = true;
    ec = terminal.finalize_runmeta_atomic(data_dir.string());
    capture_syncs = false;
    ::unsetenv("AXIOM_RUNMETA_PRUNE_SYNC");
    if (ec || directory_syncs != 2 || file_syncs != 1 ||
        std::filesystem::exists(manifest) ||
        std::filesystem::exists(data_dir / "bucket-9.rfrag-0")) {
        std::cerr << "legacy cleanup comparison did not restore 1 file + 2 directory syncs\n";
        return 1;
    }

    try {
        CheckFragmentPrefixIsolation(data_dir, fence);
        CheckEmptyFragments(data_dir, fence);
    } catch (const std::exception& error) {
        std::cerr << "fragment prefix isolation: " << error.what() << '\n';
        return 1;
    }

    std::cout << "fragment prefix isolation: native/pool cleanup, finalization and reopen\n"
              << "finalization: file_syncs=1 directory_syncs=1 stale_states=8\n"
              << "legacy comparison: file_syncs=1 directory_syncs=2\n"
              << "fragmented run metadata recovery test passed\n";
    return 0;
}
