// A tiny proactive cohort must grow the resident preterminal run, not occupy
// its last slot and manufacture demand for a rewrite of the large bottom.
// Use real durable SSTs and the normal scheduler; repeat after reopen to make
// both one-bit destination IDs serve as resident and replacement generations.
#include "bucket_id_allocator.h"
#include "bucket_metadata.h"
#include "database.h"
#include "flush.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
constexpr size_t kBottomKeys = 131072;
constexpr size_t kInitialResidentKeys = 1024;
constexpr size_t kFeederKeys = 512;
constexpr uint64_t kRouteLimit = 8ULL << 20;
using Model = std::map<size_t, uint8_t>;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(size_t index) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - i - 1] = static_cast<uint8_t>(index);
        index >>= 8;
    }
    return key;
}

std::vector<uint8_t> Value(size_t index, uint8_t generation) {
    // Include spanning records in both the large resident and hot overwrite
    // range, not just uniformly small keys whose cursors fit in one page.
    std::vector<uint8_t> value(index % 8192 == 0 ? 9000 : 72, generation);
    const auto key = Key(index);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}

axiom::DatabaseConfig Config(const std::filesystem::path& directory) {
    axiom::DatabaseConfig config;
    config.data_directory = directory.string();
    config.size_tiered = true;
    config.align_small_records = true;
    config.k_l0 = 2;
    config.k_general = 8;
    config.l0_max_generations = 2;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 64u << 10;
    config.memtable_expected_entry_bytes = 96;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.resident_pipeline_budget_bytes = 96u << 20;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 4;
    config.disable_wal = true;
    config.trlmap_bit_space_power = 20;
    config.trlmap_lookahead_bits = 12;
    config.trlmap_widen_fill_ratio = 0.0;
    config.trlmap_governor_fill_target = 0.0;
    config.malloc_trim_interval_ms = 0;
    config.fold_idle_ms = 50;
    config.fold_min_runs = 2;
    config.fold_l0_min_runs = 0;
    return config;
}

std::vector<axiom::TRLMap::LevelConfig> Levels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig level;
        level.bitSpacePower = 20;
        level.lookaheadBits = 12;
        level.valueBits = value_bits;
        level.valueMin = lo;
        level.valueMax = hi;
        levels.push_back(level);
    };
    add(1, 0, 1);     // L0 generation 0.
    add(1, 2, 3);     // L0 generation 1.
    add(2, 4, 7);     // Feeder: four routable IDs, eight physically reserved.
    add(1, 12, 13);   // Preterminal: exactly two routable IDs.
    add(0, 20, 20);   // Stable bottom: unchanged zero-bit route value.
    return levels;
}

std::vector<std::pair<uint32_t, uint32_t>> Ranges() {
    return {{0, 3}, {4, 11}, {12, 19}, {20, 22}};
}

uint32_t WriteRun(axiom::TRLMap& map, axiom::BucketIdAllocator& allocator,
                  const std::filesystem::path& directory, uint32_t tier,
                  uint32_t window, const std::vector<size_t>& keys,
                  uint8_t generation, uint64_t& sequence, Model& model) {
    std::error_code error;
    const std::string id = allocator.AllocateBucketInTier(tier, error, window);
    Require(!id.empty() && !error, "fixture run allocation failed");
    const uint32_t number = allocator.ParseBucketId(id);
    map.NotifyBucketCreated(static_cast<uint16_t>(number));
    axiom::Memtable memtable(64u << 20, 96);
    const uint64_t first_sequence = sequence;
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
        const auto key = Key(*it);
        const auto value = Value(*it, generation);
        Require(memtable.Put(key.data(), key.size(), value.data(), value.size(),
                             sequence++) == axiom::Memtable::PutResult::kInserted,
                "fixture memtable rejected a key");
        model[*it] = generation;
    }
    const auto metadata = axiom::FlushMemtables(
        {&memtable}, id, directory.string(), 16, 16, 3, &map, error,
        nullptr, true);
    Require(metadata.has_value() && !error, "fixture run flush failed");
    Require(allocator.RegisterCompactedRun(number, first_sequence,
                sequence - 1, error) && !error, "fixture registration failed");
    return number;
}

std::vector<size_t> Consecutive(size_t start, size_t count) {
    std::vector<size_t> keys;
    keys.reserve(count);
    for (size_t i = 0; i < count; ++i) keys.push_back(start + i);
    return keys;
}

void Prepare(const std::filesystem::path& directory, Model& model) {
    Require(std::filesystem::create_directory(directory), "cannot create fixture");
    {
        axiom::Database empty(Config(directory));
        empty.Shutdown();
    }
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05, 0.785);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load empty allocator");
    uint64_t sequence = 1;
    Require(WriteRun(map, allocator, directory, 3, 1,
                Consecutive(0, kBottomKeys), 1, sequence, model) == 20,
            "bottom fixture did not use its canonical route value");
    Require(WriteRun(map, allocator, directory, 2, 2,
                Consecutive(0, kInitialResidentKeys), 2, sequence, model) == 13,
            "resident fixture did not start in the upper one-bit slot");
}

void AddFeeders(const std::filesystem::path& directory, size_t round, Model& model) {
    // The engine is closed while constructing the next durable input pair.
    // Their overlapping keys test cross-run recency; their disjoint new keys
    // force the resident's population to grow on every absorption.
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05, 0.785);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot reopen fixture allocator");
    Require(allocator.GetCompleteRunsInTier(1).empty(), "old feeder survived");
    uint64_t sequence = 1000000 * (round + 1);
    for (size_t input = 0; input < 2; ++input) {
        auto keys = Consecutive(input * 128, kFeederKeys / 2);
        auto new_keys = Consecutive(kBottomKeys + round * kFeederKeys +
                                   input * (kFeederKeys / 2), kFeederKeys / 2);
        keys.insert(keys.end(), new_keys.begin(), new_keys.end());
        WriteRun(map, allocator, directory, 1, 4, keys,
                 static_cast<uint8_t>(3 + round * 2 + input), sequence, model);
    }
    Require(map.GetLevelPackedEntryCount(2) == 2 * kFeederKeys,
            "fixture lost duplicate source witnesses");
}

struct FileStamp {
    std::filesystem::path path;
    ino_t inode;
    off_t bytes;
    timespec modified;
};

std::vector<FileStamp> BottomFiles(const std::filesystem::path& directory) {
    std::vector<FileStamp> files;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const std::string name = item.path().filename().string();
        if (name.rfind("bucket-20-", 0) != 0 || item.path().extension() != ".sst")
            continue;
        struct stat st {};
        Require(::stat(item.path().c_str(), &st) == 0, "cannot stat bottom SST");
        files.push_back({item.path(), st.st_ino, st.st_size, st.st_mtim});
    }
    Require(!files.empty(), "bottom SST fixture is missing");
    return files;
}

void CheckBottomUnchanged(const std::vector<FileStamp>& files) {
    for (const auto& file : files) {
        struct stat st {};
        Require(::stat(file.path.c_str(), &st) == 0 && st.st_ino == file.inode &&
                st.st_size == file.bytes &&
                st.st_mtim.tv_sec == file.modified.tv_sec &&
                st.st_mtim.tv_nsec == file.modified.tv_nsec,
                "tiny proactive fold rewrote or retired a bottom SST");
    }
}

void CheckPoint(axiom::Database& database, const Model& model, size_t index) {
    const auto key = Key(index);
    std::error_code error;
    std::vector<uint8_t> value;
    Require(database.Get(key.data(), key.size(), value, error) && !error,
            "point lookup lost a key during destination replacement");
    Require(value == Value(index, model.at(index)),
            "point lookup returned an obsolete value during destination replacement");
}

void CheckScan(axiom::Database& database, const Model& model,
               size_t start, size_t count) {
    const auto key = Key(start);
    std::error_code error;
    std::vector<axiom::Database::ScanRecord> rows;
    Require(database.Scan(key.data(), key.size(), count, rows, error) && !error,
            "scan failed during destination replacement");
    auto expected = model.lower_bound(start);
    size_t i = 0;
    for (; expected != model.end() && i < count; ++expected, ++i) {
        Require(i < rows.size(), "scan lost a key during destination replacement");
        const auto expected_key = Key(expected->first);
        Require(std::equal(rows[i].key.begin(), rows[i].key.end(),
                           expected_key.begin(), expected_key.end()) &&
                rows[i].value == Value(expected->first, expected->second),
                "scan order, uniqueness, or newest value changed");
    }
    Require(rows.size() == i, "scan returned an extra key");
}

void CheckLayoutAndMemory(axiom::Database& database) {
    const auto layout = database.GetTRLMap()->GetLevelLayout();
    const auto expected = Levels();
    Require(layout.size() == expected.size(), "fold added a physical routing level");
    for (size_t i = 0; i < expected.size(); ++i)
        Require(layout[i].cfg.valueBits == expected[i].valueBits &&
                layout[i].cfg.valueMin == expected[i].valueMin &&
                layout[i].cfg.valueMax == expected[i].valueMax,
                "fold enlarged or changed a routing value namespace");
    const auto counts = database.RunsPerTier();
    Require(counts.size() == 4 && counts[1] <= 4 && counts[2] <= 2 && counts[3] == 1,
            "fold exceeded its existing tier capacity or replaced the bottom");
    Require(database.GetRouteTransientMemoryStats().gate_reserved_live_bytes <= kRouteLimit,
            "fold exceeded the ordinary one-bit transient budget's 8 MiB floor");
}

void RunRound(const std::filesystem::path& directory, size_t round,
              Model& model, const std::vector<FileStamp>& bottom) {
    const size_t resident_keys = kInitialResidentKeys + (round + 1) * kFeederKeys;
    {
        axiom::Database database(Config(directory));
        std::atomic<bool> done{false}, reader_ok{true};
        std::atomic<size_t> observations{0};
        std::thread reader([&] {
            try {
                do {
                    for (size_t key : {size_t{0}, size_t{127}, size_t{128}, size_t{383},
                                       kInitialResidentKeys - 1, kBottomKeys - 1,
                                       kBottomKeys + round * kFeederKeys})
                        CheckPoint(database, model, key);
                    CheckScan(database, model, 112, 288);
                    CheckScan(database, model, kBottomKeys - 16, 48);
                    CheckLayoutAndMemory(database);
                    observations.fetch_add(1, std::memory_order_relaxed);
                } while (!done.load(std::memory_order_acquire));
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                reader_ok.store(false, std::memory_order_release);
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        auto absorbed = [&] {
            const auto* map = database.GetTRLMap();
            const auto counts = database.RunsPerTier();
            return database.IdleFolds() == 1 && database.CompactionQuiescent() &&
                counts.size() == 4 && counts[1] == 0 && counts[2] == 1 &&
                map->GetLevelPackedEntryCount(2) == 0 &&
                map->GetLevelPackedEntryCount(3) == resident_keys;
        };
        while (!absorbed() && reader_ok.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(reader_ok.load() && observations.load() != 0,
                "concurrent Get/Scan checks did not complete");
        Require(absorbed(), "tiny cohort was not absorbed into one resident preterminal run");
        Require(database.GetGeometricDeepeningCount() == 0 &&
                database.GetTRLMap()->GetLevelPackedEntryCount(4) == kBottomKeys,
                "proactive absorption grew depth or changed bottom routes");
        const auto memory = database.GetRouteTransientMemoryStats();
        Require(memory.gate_reserved_live_bytes == 0 &&
                memory.gate_reserved_peak_bytes > 0 &&
                memory.gate_reserved_peak_bytes <= kRouteLimit,
                "fold leaked its route reservation or raised its transient ceiling");
        CheckBottomUnchanged(bottom);
        CheckScan(database, model, 0, model.size() + 1);
        database.Shutdown();
    }
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot inspect committed fixture");
    const auto resident = allocator.GetCompleteRunsInTier(2);
    const auto stable = allocator.GetCompleteRunsInTier(3);
    Require(allocator.GetCompleteRunsInTier(1).empty() && resident.size() == 1 &&
            resident.front().id == (round % 2 == 0 ? 12u : 13u) &&
            stable.size() == 1 && stable.front().id == 20 &&
            stable.front().min_seq == 1 && stable.front().max_seq == kBottomKeys,
            "destination IDs did not alternate or bottom identity changed");
    axiom::BucketMetadata metadata;
    Require(!metadata.load_from_disk(directory.string(),
                "bucket-" + std::to_string(resident.front().id)),
            "cannot read committed destination metadata");
    const uint64_t slot_page_limit = metadata.sstable_ids.size() *
        axiom::BucketMetadata::PAGES_PER_SSTABLE;
    Require(metadata.sstable_ids.size() > 1,
            "fixture did not exercise partition-local SST address rebasing");
    for (const auto& chunk : metadata.chunks)
        Require(chunk.start_page_index <= slot_page_limit &&
                chunk.end_page_index <= slot_page_limit &&
                chunk.readable_end_page_index <= slot_page_limit,
                "committed chunk retained an unrebased partition-local page bound");
    // Even correctly rebased metadata retains partially filled ordinal SST
    // slots. Do not densify this fixture: repeated absorption also checks that
    // the cost policy uses physical file bytes, not this virtual page extent.
    Require(metadata.num_pages() > 2 * axiom::BucketMetadata::PAGES_PER_SSTABLE,
            "fixture lost the sparse ordinal page extent needed by the policy regression");
    CheckBottomUnchanged(bottom);
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, model, 0, model.size() + 1);
    CheckLayoutAndMemory(reopened);
    reopened.Shutdown();
}

void CheckContinuedWrites(const std::filesystem::path& directory, Model& model,
                          const std::vector<FileStamp>& bottom) {
    {
        axiom::Database database(Config(directory));
        const size_t next_key = model.rbegin()->first + 1;
        for (size_t index : Consecutive(next_key, 32)) {
            const auto key = Key(index);
            const auto value = Value(index, 20);
            Require(!database.Put(key.data(), key.size(), value.data(), value.size()),
                    "writer could not progress after repeated preterminal folds");
            model[index] = 20;
        }
        const auto key = Key(0);
        const auto value = Value(0, 21);
        Require(!database.Put(key.data(), key.size(), value.data(), value.size()),
                "overwrite could not progress after repeated preterminal folds");
        model[0] = 21;
        database.ForceFlush();
        CheckPoint(database, model, 0);
        CheckScan(database, model, 0, model.size() + 1);
        database.Shutdown();
    }
    CheckBottomUnchanged(bottom);
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, model, 0, model.size() + 1);
    reopened.Shutdown();
}

void CheckRegisteredCrashRecovery(const std::filesystem::path& directory) {
    Model model;
    Prepare(directory, model);
    AddFeeders(directory, 0, model);
    const auto bottom = BottomFiles(directory);
    std::vector<std::filesystem::path> sources;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const std::string name = item.path().filename().string();
        for (uint32_t id : {6u, 7u, 13u}) {
            const std::string prefix = "bucket-" + std::to_string(id);
            if (name.compare(0, prefix.size(), prefix) == 0 &&
                name.size() > prefix.size() &&
                (name[prefix.size()] == '.' || name[prefix.size()] == '-')) {
                sources.push_back(item.path());
                break;
            }
        }
    }
    Require(sources.size() >= 12, "crash fixture lacks durable source witnesses");
    const pid_t child = ::fork();
    Require(child >= 0, "cannot fork destination-fold crash fixture");
    if (child == 0) {
        ::setenv("AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION", "1", 1);
        axiom::Database database(Config(directory));
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (std::chrono::steady_clock::now() < deadline) {
            CheckScan(database, model, 0, 32);
            std::this_thread::sleep_for(1ms);
        }
        ::_exit(89);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == 88,
            "registered destination-fold crash point was not reached");
    for (const auto& source : sources)
        Require(std::filesystem::exists(source),
                "destination fold retired an input before registered crash point");
    CheckBottomUnchanged(bottom);
    // The crash leaves two physical preterminal generations, but only the
    // original two value IDs. Reopen must recover the newest union without
    // returning overwritten resident values or forgetting incoming new keys.
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, model, 0, model.size() + 1);
    for (size_t key : {size_t{0}, size_t{128}, size_t{383},
                       kInitialResidentKeys - 1, kBottomKeys - 1, kBottomKeys})
        CheckPoint(reopened, model, key);
    reopened.Shutdown();
}

} // namespace

int main() {
    ::setenv("AXIOM_PRETERMINAL_FOLD", "1", 1);
    ::setenv("AXIOM_FUSE_UPPER_COHORTS", "0", 1);
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "0", 1);
    ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    std::string temporary = (std::filesystem::temp_directory_path() /
                            "axiom-preterminal-fold-XXXXXX").string();
    char* created = ::mkdtemp(temporary.data());
    if (created == nullptr) return 1;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } cleanup{directory};
    try {
        const auto store = directory / "store";
        Model model;
        Prepare(store, model);
        const auto bottom = BottomFiles(store);
        for (size_t round = 0; round < 3; ++round) {
            AddFeeders(store, round, model);
            RunRound(store, round, model, bottom);
        }
        CheckContinuedWrites(store, model, bottom);
        CheckRegisteredCrashRecovery(directory / "registered-crash");
    } catch (const std::exception& error) {
        std::cerr << "preterminal fold: " << error.what() << '\n';
        return 1;
    }
    std::cout << "preterminal folding preserves the bottom, reuses both one-bit IDs, "
                 "bounds routing memory, and preserves concurrent reads, scans, "
                 "continued writes, reopen and registered-crash correctness\n";
    return 0;
}
