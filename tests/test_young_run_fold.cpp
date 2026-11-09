#include "compaction_retirement_gate.h"
// A tiny proactive cohort must grow the resident preterminal run, not occupy
// its last slot and manufacture demand for a rewrite of the large bottom.
// Use real durable SSTs and the normal scheduler; repeat after reopen while
// the young run's logical value remains fixed across physical generations.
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

namespace axiom {
struct YoungRunFoldTestPeer {
    static inline std::shared_ptr<const BucketMetadata> pinned_image;
    static void CheckImbalancedBottomTopology(Database& db) {
        const size_t tiers = db.bucket_id_allocator_->NumTiers();
        const auto source = db.bucket_id_allocator_->GetCompleteRunsInTier(tiers - 2);
        const auto bottom = db.bucket_id_allocator_->GetCompleteRunsInTier(tiers - 1);
        if (source.size() != 2 || bottom.size() != 1)
            throw std::runtime_error("imbalanced bottom fixture lost its source topology");
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            const auto pages = [&](uint32_t id) { return db.bucket_metadata_.at(id)->data_pages(); };
            const uint64_t large = pages(source.front().id);
            const uint64_t small = pages(source.back().id);
            const uint64_t resident = pages(bottom.front().id);
            if (large < resident / 2 + resident % 2 || small >= large / 2)
                throw std::runtime_error("fixture does not expose aggregate-mass loophole");
        }
        const auto plans = db.SnapshotScanFoldTopology(tiers);
        if (std::any_of(plans.begin(), plans.end(), [tiers](const auto& plan) {
                return plan.source_tier + 2 == tiers;
            }))
            throw std::runtime_error("tiny sibling borrowed giant mass in production bottom planner");
    }
    static void CheckBottomTopologyPlan(Database& db) {
        const size_t tiers = db.bucket_id_allocator_->NumTiers();
        const auto plans = db.SnapshotScanFoldTopology(tiers);
        if (plans.size() != 1 || plans.front().source_tier + 2 != tiers ||
            plans.front().grow_resident || plans.front().target.removed_runs != 2)
            throw std::runtime_error("production planner excluded a substantial full bottom target");
        std::vector<uint32_t> inputs;
        for (size_t t : {tiers - 2, tiers - 1})
            for (const auto& run : db.bucket_id_allocator_->GetCompleteRunsInTier(t))
                inputs.push_back(run.id);
        uint64_t pages = 0;
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (uint32_t id : inputs) pages += db.bucket_metadata_.at(id)->data_pages();
        if (plans.front().target.work_pages != 2 * pages)
            throw std::runtime_error("bottom target hid stable-bottom rewrite cost");
    }
    static void CheckTopologyPlan(Database& db) {
        // Exercise the production snapshot builder on real immutable images,
        // including full destination capacity and noncanonical physical young
        // generations. Synthetic policy inputs alone miss wiring mistakes.
        const auto plans = db.SnapshotScanFoldTopology(db.bucket_id_allocator_->NumTiers());
        const auto source = db.bucket_id_allocator_->GetCompleteRunsInTier(1);
        const auto residents = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        if (source.size() != 2 || residents.size() != 2 || plans.size() != 1 ||
            plans.front().source_tier != 1 || !plans.front().grow_resident ||
            plans.front().target.removed_runs != source.size())
            throw std::runtime_error("production topology planner lost the stable young replacement");
        uint64_t pages = 0;
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& run : source) pages += db.bucket_metadata_.at(run.id)->data_pages();
        pages += db.bucket_metadata_.at(residents.back().id)->data_pages();
        if (plans.front().target.work_pages != 2 * pages)
            throw std::runtime_error("production topology cost omitted resident or included giant sibling");
    }
    static uint16_t PinAndInspect(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        const auto runs = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        if (runs.size() != 2) throw std::runtime_error("missing young resident");
        const uint16_t physical = static_cast<uint16_t>(runs.back().id);
        if (pinned_image) throw std::runtime_error("overlapping test pins");
        pinned_image = db.bucket_metadata_.at(physical);
        test::CompactionRetirementGate::Arm(db.config_.data_directory, pinned_image->bucket_id);
        return physical;
    }
    static void Release(Database&, uint16_t) {
        test::CompactionRetirementGate::Release();
        pinned_image.reset();
    }
    static bool Published(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return std::any_of(db.young_transitions_.begin(), db.young_transitions_.end(),
            [](const auto& item) { return item.second.output_complete; });
    }
    static bool BottomPublished(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bottom_transition_.active && db.bottom_transition_.output_complete;
    }
    static size_t ActiveWork(Database& db) {
        return db.in_flight_compactions_.load(std::memory_order_relaxed);
    }
    static void PolicyState(Database& db) {
        std::lock_guard<std::mutex> lock(db.scan_fold_mutex_);
        const auto& policy = db.scan_fold_policy_;
        std::cerr << "[test-policy] eligible=" << policy.Eligible()
                  << " scan-pressure-share=" << policy.ScanPressureShare()
                  << " rate=" << policy.ScanRate()
                  << " cpu=" << policy.CpuUtilization()
                  << " scan-service=" << policy.ScanServiceRatio()
                  << " get-service=" << policy.GetServiceRatio() << '\n';
    }
};
} // namespace axiom

namespace {

using namespace std::chrono_literals;
constexpr size_t kBottomKeys = 131072;
constexpr size_t kInitialResidentKeys = 1024;
constexpr size_t kGiantKeys = 32768;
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

void Prepare(const std::filesystem::path& directory, Model& model,
             size_t young_keys = kInitialResidentKeys, size_t giant_keys = kGiantKeys) {
    Require(std::filesystem::create_directory(directory), "cannot create fixture");
    {
        axiom::Database empty(Config(directory));
        empty.Shutdown();
    }
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load empty allocator");
    uint64_t sequence = 1;
    Require(WriteRun(map, allocator, directory, 3, 1,
                Consecutive(0, kBottomKeys), 1, sequence, model) == 20,
            "bottom fixture did not use its canonical route value");
    Require(WriteRun(map, allocator, directory, 2, 2,
                Consecutive(0, giant_keys), 2, sequence, model) == 13,
            "giant fixture did not use its separate logical value");
    Require(WriteRun(map, allocator, directory, 2, 2,
                Consecutive(0, young_keys), 3, sequence, model) == 12,
            "young fixture did not use its logical value");
}

void AddFeeders(const std::filesystem::path& directory, size_t round, Model& model) {
    // The engine is closed while constructing the next durable input pair.
    // Their overlapping keys test cross-run recency; their disjoint new keys
    // force the resident's population to grow on every absorption.
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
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
        if ((name.rfind("bucket-20-", 0) != 0 && name.rfind("bucket-13-", 0) != 0) || item.path().extension() != ".sst")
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
                "young fold rewrote or retired a giant sibling/bottom SST");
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
    Require(counts.size() == 4 && counts[1] <= 4 && counts[2] <= 3 && counts[3] == 1,
            "fold exceeded its existing tier capacity or replaced the bottom");
    Require(database.GetRouteTransientMemoryStats().gate_reserved_live_bytes <= kRouteLimit,
            "fold exceeded the ordinary one-bit transient budget's 8 MiB floor");
}

void RunRound(const std::filesystem::path& directory, size_t round,
              Model& model, const std::vector<FileStamp>& bottom,
              size_t giant_keys = kGiantKeys) {
    const size_t resident_keys = kInitialResidentKeys + (round + 1) * kFeederKeys;
    uint16_t old_physical = 0;
    {
        auto config = Config(directory);
        // Ordinary disk coalescing must finish within the30s test deadline
        // despite a60s L0-close quiet guard. A constructor/flush publication
        // is not backlog; the former global quiet timer fails this regression.
        config.fold_idle_ms = 60000;
        axiom::Database database(config);
        axiom::YoungRunFoldTestPeer::CheckTopologyPlan(database);
        const uint16_t pinned = axiom::YoungRunFoldTestPeer::PinAndInspect(database);
        old_physical = pinned;
        // Even with a foldable cohort and an expired idle timer, point-only
        // traffic must leave the two residents and all feeder data untouched.
        const auto point_deadline = std::chrono::steady_clock::now() + 650ms;
        while (std::chrono::steady_clock::now() < point_deadline) {
            CheckPoint(database, model, 128);
            CheckPoint(database, model, kBottomKeys - 1);
        }
        Require(database.IdleFolds() == 0 && !axiom::YoungRunFoldTestPeer::Published(database) &&
                database.RunsPerTier()[1] == 2, "idle point reads triggered optional coalescing");
        auto* map = database.GetTRLMap();
        const auto before = map->GetLevelLayout()[3].cfg;
        const uint32_t giant_known_bits = before.bitSpacePower + map->GetValueWidth(13);
        if (round == 0) {
            // Model an old young value with genuine width debt. No foreground
            // reader or scan-funded claim is active while constructing it.
            // Only this selected value may be re-witnessed by the fold; its
            // untouched giant sibling must retain the same known-bit ledger.
            map->DrainInsertDelta();
            std::vector<uint64_t> hashes;
            for (size_t index = 0; index < kInitialResidentKeys; ++index) {
                const auto key = Key(index);
                hashes.push_back(map->HashOfKey(key.data(), key.size()));
            }
            map->RemoveRoutesByHashBatch(hashes.data(), hashes.size(), {12});
            Require(before.lookaheadBits >= 4, "fixture cannot model selected-value width debt");
            map->NotifyBucketCreatedCapped(12,
                before.bitSpacePower + before.lookaheadBits - 3, false);
            map->PutHashBatch(hashes.data(), hashes.size(), 12, std::string());
            Require(map->GetValueWidth(12) + 3 == before.lookaheadBits,
                    "fixture failed to establish selected-value width debt");
            CheckPoint(database, model, 128);
        }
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
        auto report = std::chrono::steady_clock::now() + 5s;
        while (!axiom::YoungRunFoldTestPeer::Published(database) &&
               reader_ok.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            if (std::chrono::steady_clock::now() >= report) {
                axiom::YoungRunFoldTestPeer::PolicyState(database);
                report += 5s;
            }
            std::this_thread::sleep_for(1ms);
        }
        const bool published_while_pinned = axiom::YoungRunFoldTestPeer::Published(database);
        axiom::YoungRunFoldTestPeer::Release(database, pinned);
        auto absorbed = [&] {
            const auto* map = database.GetTRLMap();
            const auto counts = database.RunsPerTier();
            // Geometry preparation can defer an untouched claim; the counter
            // counts claims, while the route/metadata checks prove one commit.
            return database.IdleFolds() >= 1 && database.CompactionQuiescent() &&
                counts.size() == 4 && counts[1] == 0 && counts[2] == 2 &&
                map->GetLevelPackedEntryCount(2) == 0 &&
                map->GetLevelPackedEntryCount(3) == giant_keys + resident_keys;
        };
        while (!absorbed() && reader_ok.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(reader_ok.load() && observations.load() != 0,
                "concurrent Get/Scan checks did not complete");
        Require(published_while_pinned, "old reader blocked independent replacement construction/publication");
        Require(absorbed(), "young run did not absorb feeders beside its untouched sibling");
        const auto after = map->GetLevelLayout()[3].cfg;
        Require(after.bitSpacePower + map->GetValueWidth(13) == giant_known_bits &&
                map->GetValueWidth(12) == after.lookaheadBits &&
                !map->ValueWidthRefreshActive(12),
                "young refresh changed sibling known bits or left selected width debt");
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
    Require(allocator.GetCompleteRunsInTier(1).empty() && resident.size() == 2 && resident.front().id == 13 &&
            resident.back().route_value == 12 &&
            resident.back().id != old_physical &&
            resident.back().id >= 12 && resident.back().id <= 19 &&
            stable.size() == 1 && stable.front().id == 20 &&
            stable.front().min_seq == 1 && stable.front().max_seq == kBottomKeys,
            "young physical generations/logical identity or sibling changed");
    axiom::BucketMetadata metadata;
    Require(!metadata.load_from_disk(directory.string(),
                "bucket-" + std::to_string(resident.back().id)),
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
    // the cost policy excludes the holes in this virtual page extent.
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

void CheckRequiredProgress(const std::filesystem::path& directory, bool bottom_escape,
                           bool fused_l0, bool younger_larger = false) {
    Model model;
    const size_t older_keys = bottom_escape ? 3 * kBottomKeys / 4
        : younger_larger ? kInitialResidentKeys / 2 : kGiantKeys;
    Prepare(directory, model, kInitialResidentKeys,
            older_keys);
    const auto bottom = BottomFiles(directory);
    AddFeeders(directory, 0, model);
    if (bottom_escape) RunRound(directory, 0, model, bottom, older_keys); // Leave a noncanonical young generation.
    {
        axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
        map.SetInsertDeltaCap(0);
        axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
        std::error_code error;
        Require(allocator.Load(error) && !error, "cannot prepare write-pressure feeders");
        uint64_t sequence = 2000000;
        const size_t new_runs = bottom_escape ? 3 : 1;
        for (size_t i = 0; i < new_runs; ++i) {
            // The substantial existing resident cohort and these large inputs
            // justify bottom progress. Small existing cohorts must stay local
            // even when the optional repeated-rewrite estimate declines them.
            const auto keys = bottom_escape ? Consecutive(0, kBottomKeys / 3)
                : Consecutive(kBottomKeys + kFeederKeys, kFeederKeys);
            WriteRun(map, allocator, directory, 1, 4, keys,
                     static_cast<uint8_t>(30 + i), sequence, model);
        }
    }
    auto config = Config(directory);
    config.fused_l0_promotion = fused_l0;
    config.coalesced_l0_flush = false;
    config.fold_idle_ms = 0; // Required work must not consult scan demand at all.
    if (younger_larger) {
        // Correctness fixture: make the preterminal routing layout converge to
        // its existing population before feeder pressure crosses a size step.
        // The production retry bug released the claim after expanding this
        // layout, allowing the governor to shrink it before absorbing arrivals.
        config.trlmap_governor_fpr = 0.05;
        config.trlmap_widen_poll_ms = 1;
    }
    {
        axiom::Database database(config);
        if (younger_larger) {
            const auto settled_deadline = std::chrono::steady_clock::now() + 5s;
            while (!database.GetTRLMap()->GovernorSettled() &&
                   std::chrono::steady_clock::now() < settled_deadline)
                std::this_thread::sleep_for(1ms);
            Require(database.GetTRLMap()->GovernorSettled(),
                    "required growth fixture governor did not settle");
        }
        const auto initial_geometry = database.GetTRLMap()->GetLevelLayout()[3].cfg;
        const uint16_t pinned = axiom::YoungRunFoldTestPeer::PinAndInspect(database);
        const size_t first_key = model.rbegin()->first + 1;
        try {
            for (size_t flush = 0; flush < 2; ++flush) {
                for (size_t i = 0; i < 32; ++i) {
                    const size_t index = first_key + flush * 32 + i;
                    const auto key = Key(index);
                    const auto value = Value(index, 40);
                    Require(!database.Put(key.data(), key.size(), value.data(), value.size()),
                            "write could not fill the next L0 generation");
                    model[index] = 40;
                }
                database.ForceFlush();
            }
        } catch (...) {
            axiom::YoungRunFoldTestPeer::Release(database, pinned);
            throw;
        }
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        auto published = [&] {
            return bottom_escape ? axiom::YoungRunFoldTestPeer::BottomPublished(database)
                                 : axiom::YoungRunFoldTestPeer::Published(database);
        };
        // Required work is demand-driven: a tier merges only when the tier
        // above it needs room. Since 8fa00cd an L0 promotion may proceed while
        // the young fold's destination widen holds the staging namespace, so
        // the first L0 merge can take the feeder's last free slot. The feeder
        // then rests full but undemanded, as designed, and nothing is required
        // until the next L0 generation needs room. Keep writing flush-sized
        // batches, as a real workload would, until the feeder is demanded
        // again; the required young fold must then publish without any scan
        // demand while the old resident stays pinned.
        size_t next_index = first_key + 64;
        size_t extra_flushes = 0;
        constexpr size_t kMaxExtraFlushes = 8;
        auto next_write = std::chrono::steady_clock::now() + 2s;
        try {
            while (!published() && std::chrono::steady_clock::now() < deadline &&
                   (bottom_escape ||
                    (!axiom::YoungRunFoldTestPeer::BottomPublished(database) &&
                     database.GetGeometricDeepeningCount() == 0))) {
                CheckPoint(database, model, 128);
                if (extra_flushes < kMaxExtraFlushes &&
                    std::chrono::steady_clock::now() >= next_write) {
                    for (size_t i = 0; i < 32; ++i, ++next_index) {
                        const auto key = Key(next_index);
                        const auto value = Value(next_index, 41);
                        Require(!database.Put(key.data(), key.size(), value.data(), value.size()),
                                "write could not fill the next L0 generation");
                        model[next_index] = 41;
                    }
                    database.ForceFlush();
                    ++extra_flushes;
                    next_write = std::chrono::steady_clock::now() + 2s;
                }
                std::this_thread::sleep_for(1ms);
            }
        } catch (...) {
            axiom::YoungRunFoldTestPeer::Release(database, pinned);
            throw;
        }
        const bool progressed = published();
        const bool required = axiom::YoungRunFoldTestPeer::ActiveWork(database) != 0;
        const bool grew_geometry = database.GetTRLMap()->GetLevelLayout()[3].cfg.bitSpacePower >
            initial_geometry.bitSpacePower;
        std::string tiers;
        const auto per_tier = database.RunsPerTier();
        for (size_t tier = 0; tier < per_tier.size(); ++tier)
            tiers += " t" + std::to_string(tier) + "=" + std::to_string(per_tier[tier]) +
                (database.UpstreamNeedsRoom(static_cast<uint32_t>(tier)) ? "/demanded" : "");
        axiom::YoungRunFoldTestPeer::Release(database, pinned);
        Require(progressed && required && database.IdleFolds() == 0,
                (std::string("capacity progress waited for scans or the wrong destination (progressed=") +
                    std::to_string(progressed) + " required=" + std::to_string(required) +
                    " idle_folds=" + std::to_string(database.IdleFolds()) +
                    " extra_flushes=" + std::to_string(extra_flushes) + " runs:" + tiers +
                    ")").c_str());
        Require(!younger_larger || grew_geometry,
                "required growth regression did not cross a routing size boundary");
        while (!database.CompactionQuiescent() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        Require(database.CompactionQuiescent(), "required work failed to drain");
        if (!bottom_escape) CheckBottomUnchanged(bottom);
        else {
            Require(!std::filesystem::exists(directory / ("bucket-" + std::to_string(pinned) + ".rbind")),
                    "ordinary bottom fold left a retired logical-generation binding");
            Require(database.GetTRLMap()->GetLevelPackedEntryCount(3) == 0,
                    "bottom fold did not retire both penultimate logical values");
        }
        Require(database.GetRouteTransientMemoryStats().gate_reserved_live_bytes == 0 &&
                database.GetRouteTransientMemoryStats().gate_reserved_peak_bytes <= kRouteLimit,
                "required progress exceeded or leaked its transient route bound");
        CheckScan(database, model, 0, model.size() + 1);
        database.Shutdown();
    }
    axiom::Database reopened(config);
    CheckScan(reopened, model, 0, model.size() + 1);
    CheckPoint(reopened, model, 128);
    reopened.Shutdown();
}

void CheckImbalancedOptionalBottom(const std::filesystem::path& directory) {
    Model model;
    // The old giant by itself exceeds half the bottom. Existing young-run
    // tests used a giant below that threshold and missed this admission bug.
    Prepare(directory, model, kInitialResidentKeys, 3 * kBottomKeys / 4);
    const auto protected_files = BottomFiles(directory);
    {
        axiom::Database database(Config(directory));
        axiom::YoungRunFoldTestPeer::CheckImbalancedBottomTopology(database);
        const auto deadline = std::chrono::steady_clock::now() + 1200ms;
        do {
            CheckScan(database, model, 0, 64);
            CheckPoint(database, model, kBottomKeys - 1);
        } while (std::chrono::steady_clock::now() < deadline);
        Require(database.IdleFolds() == 0 && database.GetGeometricDeepeningCount() == 0,
                "scan demand let a tiny sibling deepen and rewrite the bottom");
        CheckBottomUnchanged(protected_files);
        database.Shutdown();
    }
    // A rejected whole-bottom job must leave a usable growth path. The
    // existing full-destination mechanism absorbs real feeders into the young
    // value while both giant SST sets remain unchanged, including on reopen.
    AddFeeders(directory, 0, model);
    {
        axiom::Database database(Config(directory));
        axiom::YoungRunFoldTestPeer::CheckTopologyPlan(database);
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (database.IdleFolds() == 0 && std::chrono::steady_clock::now() < deadline) {
            CheckScan(database, model, 0, 64);
            std::this_thread::sleep_for(1ms);
        }
        while (!database.CompactionQuiescent() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        Require(database.IdleFolds() != 0 && database.CompactionQuiescent() &&
                    database.GetBucketIdAllocator()->GetCompleteRunsInTier(1).empty(),
                "bottom balance guard stranded small-run growth");
        CheckBottomUnchanged(protected_files);
        CheckLayoutAndMemory(database);
        const auto memory = database.GetRouteTransientMemoryStats();
        Require(memory.gate_reserved_live_bytes == 0 &&
                    memory.gate_reserved_peak_bytes <= kRouteLimit,
                "imbalanced-source growth exceeded or retained route scratch");
        CheckScan(database, model, 0, model.size() + 1);
        database.Shutdown();
    }
    axiom::Database reopened(Config(directory));
    CheckBottomUnchanged(protected_files);
    CheckScan(reopened, model, 0, model.size() + 1);
    reopened.Shutdown();
}

void CheckOptionalBottomProgress(const std::filesystem::path& directory) {
    Model model;
    // A genuinely accumulated penultimate cohort, not the tiny young run in
    // the other regressions: 3/4 of the bottom's population before dedup.
    Prepare(directory, model, kBottomKeys / 4, kBottomKeys / 2);
    const auto original_files = BottomFiles(directory);
    {
        axiom::Database database(Config(directory));
        axiom::YoungRunFoldTestPeer::CheckBottomTopologyPlan(database);
        const auto point_deadline = std::chrono::steady_clock::now() + 650ms;
        while (std::chrono::steady_clock::now() < point_deadline) {
            CheckPoint(database, model, 128);
            CheckPoint(database, model, kBottomKeys - 1);
        }
        Require(database.IdleFolds() == 0 && database.GetGeometricDeepeningCount() == 0,
                "full penultimate cohort rewrote bottom for point-only traffic");
        CheckBottomUnchanged(original_files);
        const auto bottom_before = database.GetTRLMap()->GetLevelLayout()[4].cfg;
        const uint16_t pinned = axiom::YoungRunFoldTestPeer::PinAndInspect(database);
        std::atomic<bool> done{false}, reader_ok{true};
        std::atomic<size_t> observations{0};
        std::thread reader([&] {
            try {
                do {
                    CheckPoint(database, model, 128);
                    CheckPoint(database, model, kBottomKeys - 1);
                    CheckScan(database, model, 112, 288);
                    CheckScan(database, model, kBottomKeys / 2 - 16, 96);
                    observations.fetch_add(1, std::memory_order_relaxed);
                } while (!done.load(std::memory_order_acquire));
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                reader_ok.store(false, std::memory_order_release);
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        auto report = std::chrono::steady_clock::now() + 5s;
        while (!axiom::YoungRunFoldTestPeer::BottomPublished(database) &&
               reader_ok.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            if (std::chrono::steady_clock::now() >= report) {
                axiom::YoungRunFoldTestPeer::PolicyState(database);
                report += 5s;
            }
            std::this_thread::sleep_for(1ms);
        }
        const bool published = axiom::YoungRunFoldTestPeer::BottomPublished(database);
        axiom::YoungRunFoldTestPeer::Release(database, pinned);
        while (!database.CompactionQuiescent() && reader_ok.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(reader_ok.load() && observations.load() != 0 && published,
                "optional bottom fold lost concurrent reads or publication overlap");
        Require(database.CompactionQuiescent() && database.IdleFolds() != 0,
                "scan pressure did not complete the optional bottom target");
        const auto tiers = database.RunsPerTier();
        Require(tiers.size() == 5 && tiers.back() == 1 &&
                std::all_of(tiers.begin(), tiers.end() - 1, [](size_t runs) { return runs == 0; }) &&
                database.GetGeometricDeepeningCount() == 1,
                "optional target bypassed normal deepening or stranded its reindexed cohort");
        const auto bottom_after = database.GetTRLMap()->GetLevelLayout()[4].cfg;
        Require(bottom_before.valueMin == bottom_after.valueMin &&
                bottom_before.valueMax == bottom_after.valueMax && bottom_after.valueBits == 0 &&
                database.GetTRLMap()->GetLevelPackedEntryCount(4) == model.size() &&
                database.GetTRLMap()->GetLevelPackedEntryCount(3) == 0,
                "optional bottom fold changed the stable value or exact route population");
        const auto memory = database.GetRouteTransientMemoryStats();
        Require(memory.gate_reserved_live_bytes == 0 &&
                memory.gate_reserved_peak_bytes > 0 && memory.gate_reserved_peak_bytes <= kRouteLimit,
                "optional bottom fold exceeded or leaked its transient route bound");
        CheckScan(database, model, 0, model.size() + 1);
        database.Shutdown();
    }
    axiom::Database reopened(Config(directory));
    CheckPoint(reopened, model, 128);
    CheckPoint(reopened, model, kBottomKeys - 1);
    CheckScan(reopened, model, 0, model.size() + 1);
    reopened.Shutdown();
}

void CheckRegisteredCrashRecovery(const std::filesystem::path& directory, bool before_marker) {
    Model model;
    Prepare(directory, model);
    AddFeeders(directory, 0, model);
    const auto bottom = BottomFiles(directory);
    std::vector<std::filesystem::path> sources;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const std::string name = item.path().filename().string();
        for (uint32_t id : {6u, 7u, 12u}) {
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
        ::setenv(before_marker ? "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION" :
                 "AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION", "1", 1);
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
            WEXITSTATUS(status) == (before_marker ? 87 : 88),
            "registered destination-fold crash point was not reached");
    for (const auto& source : sources)
        Require(std::filesystem::exists(source),
                "destination fold retired an input before registered crash point");
    CheckBottomUnchanged(bottom);
    // The crash leaves two physical preterminal generations, but only the
    // original two value IDs. Reopen must recover the newest union without
    // returning overwritten resident values or forgetting incoming new keys.
    auto recovery_config = Config(directory);
    recovery_config.fold_idle_ms = 0;
    axiom::Database reopened(recovery_config);
    CheckScan(reopened, model, 0, model.size() + 1);
    for (size_t key : {size_t{0}, size_t{128}, size_t{383},
                       kInitialResidentKeys - 1, kBottomKeys - 1, kBottomKeys})
        CheckPoint(reopened, model, key);
    reopened.Shutdown();
}

} // namespace

int main(int argc, char** argv) {
    ::setenv("AXIOM_PRETERMINAL_FOLD", "1", 1);
    ::setenv("AXIOM_FUSE_UPPER_COHORTS", "0", 1);
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "0", 1);
    ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    std::string temporary = (std::filesystem::temp_directory_path() /
                            "axiom-young-run-fold-XXXXXX").string();
    char* created = ::mkdtemp(temporary.data());
    if (created == nullptr) return 1;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } cleanup{directory};
    try {
        if (argc == 2 && std::string(argv[1]) == "--required-small-bottom") {
            CheckRequiredProgress(directory / "required-small-bottom", false, false, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--imbalanced-bottom") {
            CheckImbalancedOptionalBottom(directory / "imbalanced-bottom");
            return 0;
        }
        const auto store = directory / "store";
        Model model;
        Prepare(store, model);
        const auto bottom = BottomFiles(store);
        for (size_t round = 0; round < 3; ++round) {
            AddFeeders(store, round, model);
            RunRound(store, round, model, bottom);
        }
        CheckContinuedWrites(store, model, bottom);
        CheckRegisteredCrashRecovery(directory / "registered-crash", false);
        CheckRegisteredCrashRecovery(directory / "pre-marker-crash", true);
        CheckRequiredProgress(directory / "required-young", false, false);
        CheckRequiredProgress(directory / "required-small-bottom", false, false, true);
        CheckRequiredProgress(directory / "required-bottom", true, false);
        // FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out
        // and opening with it is rejected, so its two cases are not run.
        // The fused variant also regresses a tiny promotion whose inline
        // admission formerly omitted each route worker's fixed sort workspace.
        // CheckRequiredProgress(directory / "fused-required-young", false, true);
        // CheckRequiredProgress(directory / "fused-required-bottom", true, true);
        CheckOptionalBottomProgress(directory / "scan-optional-bottom");
        CheckImbalancedOptionalBottom(directory / "imbalanced-bottom");
    } catch (const std::exception& error) {
        std::cerr << "preterminal fold: " << error.what() << '\n';
        return 1;
    }
    std::cout << "young-run folding preserves giant/bottom and logical identity, "
                 "bounds routing memory, and preserves concurrent reads, scans, "
                 "continued writes, reopen and both commit-side crash boundaries\n";
    return 0;
}
