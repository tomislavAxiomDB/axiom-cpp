#include "bucket_id_allocator.h"
#include "database.h"
#include "flush.h"
#include "flush_sort_executor.h"
#include "flush_workspace.h"
#include "sorted_run_reader.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>
#include <zstd.h>

namespace {

constexpr size_t kRecords = 100003;
constexpr size_t kShards = 4;
constexpr uint64_t kSstBytes = 64ull << 20;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<uint8_t> KeyFor(size_t index) {
    // The normal 23-byte key and 120-byte value encode to 145 bytes. Shared
    // prefixes also exercise the range splitter's full-key tie breaking.
    std::vector<uint8_t> key(23, 'k');
    uint64_t ordinal = index;
    for (size_t byte = 0; byte < 8; ++byte) {
        key[key.size() - 1 - byte] = static_cast<uint8_t>(ordinal);
        ordinal >>= 8;
    }
    return key;
}

std::vector<uint8_t> ValueFor(size_t index, unsigned version, bool rollover) {
    // Even four lanes must each cross a 64 MiB SST boundary.
    size_t bytes = rollover ? 3000 : 120;
    if (!rollover) {
        if (index % 4093 == 0) bytes = 70000;
        else if (index % 509 == 0) bytes = 9000;
        else if (index % 257 == 0) bytes = 0;
        else if (index % 31 == 0) bytes = 127;
        else if (index % 37 == 0) bytes = 128;
    }
    std::vector<uint8_t> value(bytes);
    for (size_t byte = 0; byte < bytes; ++byte)
        value[byte] = static_cast<uint8_t>(index * 131 + byte * 17 + version * 29);
    return value;
}

unsigned WinningVersion(size_t index) { return index % 7 == 0 ? 2 : 1; }

std::string SegmentName(uint64_t id) {
    std::ostringstream name;
    name << "bucket-0-" << std::hex << std::setfill('0') << std::setw(4) << id;
    return name.str();
}

std::vector<std::string> SstPaths(const std::filesystem::path& directory,
                                  const axiom::BucketMetadata& metadata) {
    std::vector<std::string> paths;
    for (uint64_t id : metadata.sstable_ids)
        paths.push_back((directory / (SegmentName(id) + ".sst")).string());
    return paths;
}

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    Require(bool(stream), "cannot open " + path.string());
    const auto bytes = stream.tellg();
    Require(bytes >= 0, "cannot size " + path.string());
    std::vector<uint8_t> result(static_cast<size_t>(bytes));
    stream.seekg(0);
    if (!result.empty()) {
        stream.read(reinterpret_cast<char*>(result.data()), result.size());
        Require(bool(stream), "short read " + path.string());
    }
    return result;
}

std::vector<uint8_t> ReadWitness(const std::filesystem::path& path) {
    const auto compressed = ReadBytes(path);
    const uint64_t size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
    Require(size != ZSTD_CONTENTSIZE_ERROR && size != ZSTD_CONTENTSIZE_UNKNOWN &&
                size <= (16u << 20), "invalid bounded witness frame " + path.string());
    std::vector<uint8_t> decoded(size);
    uint8_t empty = 0;
    const size_t actual = ZSTD_decompress(decoded.empty() ? &empty : decoded.data(),
        decoded.size(), compressed.data(), compressed.size());
    Require(!ZSTD_isError(actual) && actual == decoded.size(),
            "cannot decode witness " + path.string());
    return decoded;
}

void CheckScanAndWitnesses(const std::filesystem::path& directory,
                           const axiom::BucketMetadata& metadata,
                           const axiom::TRLMap& routes, bool rollover) {
    std::vector<std::vector<uint8_t>> witnesses;
    std::vector<size_t> offsets(metadata.sstable_ids.size(), 0);
    for (uint64_t id : metadata.sstable_ids)
        witnesses.push_back(ReadWitness(directory / (SegmentName(id) + ".trl")));
    axiom::SortedRunReader reader;
    Require(reader.Open(SstPaths(directory, metadata),
        (directory / "bucket-0.vpmeta").string(), false, 0, false),
        "cannot scan " + directory.string());
    std::vector<uint8_t> key, value;
    for (size_t index = 0; index < kRecords; ++index) {
        const auto expected_key = KeyFor(index);
        Require(reader.Next(key, value) && key == expected_key &&
                    value == ValueFor(index, WinningVersion(index), rollover),
                "sorted output/duplicate winner mismatch at " + std::to_string(index));
        const size_t sst = reader.GetLastRecordSstIndex();
        Require(sst < witnesses.size(), "record has invalid SST ordinal");
        const auto& witness = witnesses[sst];
        size_t& offset = offsets[sst];
        Require(offset < witness.size(), "missing record-start witness");
        const unsigned width = witness[offset++];
        Require(width != 0 && width <= 64 && width % 8 == 0,
                "invalid witness width");
        const size_t payload = width / 8;
        Require(payload <= witness.size() - offset, "truncated witness record");
        uint64_t stored = 0;
        for (size_t byte = 0; byte < payload; ++byte)
            stored |= uint64_t{witness[offset++]} << (8 * byte);
        const uint64_t hash = routes.HashOfKey(key.data(), key.size());
        Require(stored == (width == 64 ? hash : hash >> (64 - width)),
                "witness associated with the wrong SST or duplicate winner: index=" +
                    std::to_string(index) + " sst=" + std::to_string(sst) +
                    " directory=" + directory.string());
    }
    Require(!reader.Next(key, value), "extra sorted records");
    for (size_t sst = 0; sst < offsets.size(); ++sst)
        Require(offsets[sst] == witnesses[sst].size(), "extra SST witness records");
}

void CheckMetadataAndSeeks(const std::filesystem::path& directory,
                           const axiom::BucketMetadata& metadata, bool rollover) {
    axiom::BucketMetadata loaded;
    Require(!loaded.load_from_disk(directory.string(), "bucket-0"),
            "cannot reload durable metadata");
    Require(loaded.sstable_ids == metadata.sstable_ids &&
                loaded.valid_pages_bitmap == metadata.valid_pages_bitmap &&
                loaded.chunk_separators == metadata.chunk_separators &&
                loaded.chunks.size() == metadata.chunks.size() &&
                loaded.num_pages() == metadata.num_pages(),
            "durable metadata differs from returned metadata");
    Require(metadata.chunk_separators.size() + 1 == metadata.chunks.size(),
            "stitched chunk separator cardinality is wrong");
    for (size_t index = 0; index < loaded.chunks.size(); ++index) {
        const auto& a = loaded.chunks[index];
        const auto& b = metadata.chunks[index];
        Require(a.start_page_index == b.start_page_index &&
                    a.end_page_index == b.end_page_index &&
                    a.readable_end_page_index == b.readable_end_page_index &&
                    a.num_separators == b.num_separators &&
                    a.compressed_data == b.compressed_data &&
                    a.start_page_index < a.end_page_index &&
                    a.end_page_index <= metadata.sstable_ids.size() * 16384ull,
                "invalid stitched chunk coordinates or fence bytes");
        Require(loaded.dump_chunk_separators(index).size() == a.num_separators,
                "undecodable stitched fence chunk");
    }

    std::vector<size_t> probes{0, 1, kRecords / 2 - 1, kRecords / 2,
                               kRecords / 2 + 1, kRecords - 2, kRecords - 1};
    for (size_t index = 0; index < kRecords; index += 997) probes.push_back(index);
    const auto paths = SstPaths(directory, loaded);
    for (size_t index : probes) {
        const auto expected = KeyFor(index);
        const size_t page = loaded.find_candidate_page(expected);
        Require(page != SIZE_MAX && loaded.is_page_valid(page),
                "fences did not identify a valid record-start page");
        const size_t ordinal = page / 16384;
        Require(ordinal < paths.size() &&
                    loaded.get_sstable_path(page, directory.string()) == paths[ordinal] &&
                    (page % 16384) * 4096 < std::filesystem::file_size(paths[ordinal]),
                "logical page incorrectly used a sparse physical SST ID");
        axiom::SortedRunReader reader;
        Require(reader.Open(paths, (directory / "bucket-0.vpmeta").string(),
                            true, page, false, nullptr, 4096),
                "cannot seek to stitched candidate page");
        std::vector<uint8_t> key, value;
        bool found = false;
        for (size_t attempts = 0; attempts < 4096 && reader.Next(key, value); ++attempts) {
            if (key < expected) continue;
            found = key == expected &&
                    value == ValueFor(index, WinningVersion(index), rollover);
            break;
        }
        Require(found, "point-style seek failed at " + std::to_string(index));
    }
}

axiom::DatabaseConfig RecoveryConfig(const std::filesystem::path& directory) {
    axiom::DatabaseConfig config;
    config.data_directory = directory.string();
    config.disable_wal = true;
    config.size_tiered = true;
    config.k_l0 = 8;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    config.fold_idle_ms = 0;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.trlmap_bit_space_power = 17;
    config.trlmap_lookahead_bits = 16;
    config.trlmap_value_bits = 8;
    config.malloc_trim_interval_ms = 0;
    return config;
}

void CheckDatabaseRecovery(const std::filesystem::path& directory, bool rollover) {
    std::error_code error;
    axiom::BucketIdAllocator allocator(directory.string(), 255);
    // This direct-flush fixture occupies L0, not a compacted output tier.
    // Persist the same generation identity as normal flush admission; a
    // compacted-run marker alone deliberately has no .l0gen record.
    const auto config = RecoveryConfig(directory);
    // The allocator takes the highest free ID in a range. Bind the generation
    // with real L0 siblings before reserving its other IDs. Generic reservations
    // leave no generation owner, so the whole-range allocator correctly chooses
    // another free range instead of the partially reserved one.
    std::vector<uint32_t> reserved;
    for (uint32_t slot = 0; slot + 1 < config.k_l0; ++slot) {
        const auto id = allocator.AllocateForL0(1, 1, 0, slot, 1,
            config.k_l0, config.l0_max_generations, error);
        Require(!id.empty() && !error, "cannot reserve fixture's unused L0 IDs");
        reserved.push_back(allocator.ParseBucketId(id));
    }
    Require(allocator.AllocateForL0(1, 2 * kRecords, 0, config.k_l0 - 1, 1,
                config.k_l0, config.l0_max_generations, error) == "bucket-0" &&
                !error, "cannot register recovery fixture's L0 run");
    allocator.NotifyL0Complete(0);
    for (uint32_t id : reserved)
        Require(allocator.RemoveRun(id, error) && !error,
                "cannot retire fixture's unused L0 siblings");
    axiom::Database reopened(RecoveryConfig(directory));
    Require(reopened.GetTRLMap()->ReplaySucceeded(),
            "routing replay failed; recency fallback must not hide missing witnesses");
    std::vector<size_t> probes{0, kRecords / 2 - 1, kRecords / 2,
                               kRecords / 2 + 1, kRecords - 1};
    for (size_t index = 0; index < kRecords; index += 997) probes.push_back(index);
    for (size_t index : probes) {
        const auto key = KeyFor(index);
        std::vector<uint8_t> value;
        const auto candidates = reopened.GetTRLMap()->Get(key.data(), key.size());
        // Recovery closes this L0 cohort, so a background promotion may have
        // already replaced bucket-0. Require a route AND the correct value
        // below, not a physical ID that normal compaction is allowed to retire.
        Require(!candidates.empty(), "replayed key has no live route");
        Require(reopened.Get(key.data(), key.size(), value, error) && !error &&
                    value == ValueFor(index, WinningVersion(index), rollover),
                "witness-backed recovery point read failed at " + std::to_string(index));
    }
    reopened.Shutdown();
}

void TestCase(const std::filesystem::path& directory, bool aligned, bool rollover,
              bool funded_workspace = false) {
    std::vector<std::unique_ptr<axiom::Memtable>> owned;
    std::vector<axiom::Memtable*> tables;
    // A small-I/O fixture with many chunks crosses the same assembly cap as
    // a multi-GB production batch. Fund it through a genuine live set token.
    axiom::MemtableBudgetController budget(2ull << 30, 2ull << 30, 4096);
    std::unique_ptr<axiom::MemtableSet> funded_set;
    if (funded_workspace) {
        auto token = budget.Reserve(2ull << 30);
        const size_t extra = axiom::AdditionalFlushWorkspaceBytes(token.bytes());
        const size_t resident = (token.bytes() - extra) / kShards;
        funded_set = std::make_unique<axiom::MemtableSet>(kShards, 128u << 20,
            192, resident, std::move(token), extra);
        tables = funded_set->GetMemtables();
    }
    for (size_t shard = 0; !funded_workspace && shard < kShards; ++shard) {
        owned.push_back(std::make_unique<axiom::Memtable>(128u << 20,
                                                        rollover ? 3100 : 192));
        tables.push_back(owned.back().get());
    }
    // Descending insertion requires a real sort. Duplicates cross shard and
    // prospective median boundaries; the higher sequence must appear once.
    for (size_t index = kRecords; index-- > 0;) {
        const auto key = KeyFor(index);
        for (unsigned version = 1; version <= WinningVersion(index); ++version) {
            const auto value = ValueFor(index, version, rollover);
            const size_t shard = (index + version - 1) % kShards;
            Require(tables[shard]->Put(key.data(), key.size(), value.data(), value.size(),
                        index * 2 + version) == axiom::Memtable::PutResult::kInserted,
                    "fixture memtable unexpectedly filled");
        }
    }

    const size_t chunk_pages = funded_workspace ? 2 : (rollover ? 256 : 16);
    const size_t reserved = funded_set ? funded_set->FlushWorkspaceBytes() : 0;
    if (funded_workspace) {
        uint64_t bytes = 0;
        for (auto* table : tables) bytes += table->GetSize();
        const auto estimate = axiom::EstimateFlushWorkspace(kShards, 23, 16,
            chunk_pages, bytes, aligned, 4);
        Require(estimate && estimate->required_bytes >
                    axiom::kLegacyFlushWorkspaceBytes,
                "funded integration fixture did not cross the old allowance");
        Require(estimate->required_bytes <=
                    axiom::kLegacyFlushWorkspaceBytes + reserved,
                "funded integration fixture exceeds its charged allowance");
    }

    for (size_t workers : {1u, 2u, 4u}) {
        const bool parallel = workers != 1;
        const auto output = directory / (parallel
            ? "parallel-" + std::to_string(workers) : "serial");
        std::filesystem::create_directories(output);
        // Persist a real empty database's layout before injecting the direct
        // FlushMemtables output. Recovery correctly rejects run markers with
        // no durable tier geometry; a collection of SSTs alone is not a DB.
        {
            axiom::Database empty(RecoveryConfig(output));
            empty.Shutdown();
        }
        axiom::FlushSortExecutor executor(workers);
        axiom::BucketMetadata metadata;
        {
            axiom::TRLMap routes(1u << 17, 16, 8);
            std::error_code error;
            auto result = axiom::FlushMemtables(tables, "bucket-0", output.string(),
                16, chunk_pages, 3, &routes, error, &executor, aligned, reserved);
            Require(result.has_value() && !error, "FlushMemtables failed: " + error.message());
            metadata = std::move(*result);
            if (!rollover)
                Require(parallel ? metadata.sstable_ids.size() == workers
                                 : metadata.sstable_ids.size() == 1,
                        "fixture did not exercise native parallel and serial paths");
            else {
                size_t full_ssts = 0;
                for (const auto& path : SstPaths(output, metadata))
                    full_ssts += std::filesystem::file_size(path) == kSstBytes;
                Require(full_ssts >= workers,
                        "fixture did not cross 64MiB within the producer lanes");
            }
            CheckScanAndWitnesses(output, metadata, routes, rollover);
            CheckMetadataAndSeeks(output, metadata, rollover);
        }
        if (parallel) {
            // Make sparse physical naming unconditional even if a future ID
            // bound happens to leave no gap for this particular input shape.
            // Logical metadata coordinates must continue to use SST ordinals.
            std::vector<uint64_t> remapped;
            for (size_t ordinal = 0; ordinal < metadata.sstable_ids.size(); ++ordinal) {
                const uint64_t old_id = metadata.sstable_ids[ordinal];
                const uint64_t new_id = 1000000 + ordinal * 13;
                for (const char* suffix : {".sst", ".trl"})
                    std::filesystem::rename(output / (SegmentName(old_id) + suffix),
                                             output / (SegmentName(new_id) + suffix));
                remapped.push_back(new_id);
            }
            metadata.sstable_ids.assign(remapped.begin(), remapped.end());
            Require(!metadata.save_runmeta_atomic(output.string()),
                    "cannot commit sparse-ID fixture metadata");
            CheckMetadataAndSeeks(output, metadata, rollover);
        }
        CheckDatabaseRecovery(output, rollover);
    }
    std::cout << "parallel flush case passed: aligned=" << aligned
              << " rollover=" << rollover << " records=" << kRecords << '\n';
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    const auto directory = std::filesystem::temp_directory_path() /
        ("axiom-parallel-flush-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    try {
        TestCase(directory / "aligned", true, false);
        TestCase(directory / "streamed", false, false);
        TestCase(directory / "rollover", true, true);
        TestCase(directory / "funded-workspace", true, false, true);
    } catch (const std::exception& error) {
        std::cerr << "parallel flush test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
