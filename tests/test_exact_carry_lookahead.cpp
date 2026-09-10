#include "bucket_id_allocator.h"
#include "database.h"
#include "flush.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
constexpr size_t kLargeKeys = 65536;
constexpr size_t kUpperKeys = 4096;
constexpr size_t kL0Keys = 256;
constexpr uint64_t kRouteLimit = 8u << 20;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(size_t index) {
    std::array<uint8_t, 8> result{};
    for (size_t i = 0; i < result.size(); ++i) {
        result[result.size() - 1 - i] = static_cast<uint8_t>(index);
        index >>= 8;
    }
    return result;
}

std::vector<uint8_t> Value(size_t index, uint8_t generation) {
    std::vector<uint8_t> result(index % 8192 == 0 ? 9000 : 72, generation);
    const auto key = Key(index);
    std::copy(key.begin(), key.end(), result.begin());
    return result;
}

uint8_t Winner(size_t index) {
    return index < kL0Keys ? 13 : (index < kUpperKeys ? 11 : 4);
}

axiom::DatabaseConfig Config(const std::filesystem::path& directory) {
    axiom::DatabaseConfig c;
    c.data_directory = directory.string();
    c.size_tiered = true;
    c.k_l0 = 2;
    c.k_general = 8;
    c.l0_max_generations = 2;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10;
    c.memtable_expected_entry_bytes = 96;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.merge_partitions = 4;
    c.disable_wal = true;
    c.trlmap_bit_space_power = 20;
    c.trlmap_lookahead_bits = 12;
    c.trlmap_widen_fill_ratio = 0;
    c.trlmap_governor_fill_target = 0;
    c.malloc_trim_interval_ms = 0;
    return c;
}

std::vector<axiom::TRLMap::LevelConfig> Levels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig c;
        c.bitSpacePower = 20;
        c.lookaheadBits = 12;
        c.valueBits = bits;
        c.valueMin = lo;
        c.valueMax = hi;
        levels.push_back(c);
    };
    add(1, 0, 1);
    add(1, 2, 3);
    add(2, 4, 7);
    add(1, 12, 13);
    add(0, 20, 20);
    return levels;
}

std::vector<std::pair<uint32_t, uint32_t>> Ranges() {
    return {{0, 3}, {23, 30}, {4, 11}, {12, 19}, {20, 22}};
}

struct Fixture {
    std::vector<std::filesystem::path> l0_files;
    std::vector<std::filesystem::path> upper_files;
    std::vector<std::filesystem::path> lower_files;
};

Fixture Prepare(const std::filesystem::path& directory, bool eligible) {
    Require(std::filesystem::create_directory(directory), "cannot create fixture");
    { axiom::Database empty(Config(directory)); empty.Shutdown(); }
    std::vector<uint32_t> l0_ids, upper_ids, lower_ids;
    {
        axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05, 0.785);
        auto front = Levels().front();
        front.valueBits = 3;
        front.valueMin = 23;
        front.valueMax = 30;
        Require(map.AddLevel(front), "cannot append front tier");
        map.SetInsertDeltaCap(0);
        axiom::BucketIdAllocator allocator(directory.string(), 30, Ranges());
        std::error_code error;
        Require(allocator.Load(error) && !error, "cannot load allocator");
        uint64_t sequence = 1;
        auto write = [&](uint8_t generation, size_t count, uint32_t tier,
                         uint32_t l0_slot = 0) {
            const uint64_t first = sequence;
            const uint64_t last = sequence + count - 1;
            const auto id = tier == 0
                ? allocator.AllocateForL0(first, last, 1, l0_slot, 1, 2, 2, error)
                : allocator.AllocateBucketInTier(tier, error, tier == 1 ? 8 : 4);
            Require(!id.empty() && !error, "cannot allocate source");
            const uint32_t number = allocator.ParseBucketId(id);
            map.NotifyBucketCreated(static_cast<uint16_t>(number));
            axiom::Memtable memtable(16u << 20, 96);
            for (size_t index = count; index-- > 0;) {
                const auto key = Key(index);
                const auto value = Value(index, generation);
                Require(memtable.Put(key.data(), key.size(), value.data(), value.size(),
                                     sequence++) == axiom::Memtable::PutResult::kInserted,
                        "fixture memtable rejected key");
            }
            const auto metadata = axiom::FlushMemtables(
                {&memtable}, id, directory.string(), 16, 16, 3, &map, error, nullptr, true);
            Require(metadata.has_value() && !error, "fixture flush failed");
            if (tier == 0) {
                allocator.NotifyL0Complete(number);
                l0_ids.push_back(number);
            } else {
                Require(allocator.RegisterCompactedRun(number, first, last, error) && !error,
                        "source registration failed");
                (tier == 1 ? upper_ids : lower_ids).push_back(number);
            }
        };
        // Positive: K4-1 older runs; negative: K4-2, so the larger carry cannot
        // be enabled by one promotion and must not suppress the smaller carry.
        for (uint8_t generation = eligible ? 2 : 3; generation <= 4; ++generation)
            write(generation, kLargeKeys, 2);
        for (uint8_t generation = 5; generation <= 11; ++generation)
            write(generation, kUpperKeys, 1);
        write(12, kL0Keys, 0, 0);
        write(13, kL0Keys, 0, 1);
        Require(map.GetLevelPackedEntryCount(2) == (eligible ? 3 : 2) * kLargeKeys &&
                map.GetLevelPackedEntryCount(5) == 7 * kUpperKeys &&
                map.GetLevelPackedEntryCount(1) == 2 * kL0Keys,
                "fixture route populations do not match the two carry opportunities");
    }
    Fixture fixture;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const auto name = item.path().filename().string();
        auto collect = [&](const std::vector<uint32_t>& ids,
                           std::vector<std::filesystem::path>& files) {
            for (const auto id : ids) {
                const auto prefix = "bucket-" + std::to_string(id);
                if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                    (name[prefix.size()] == '.' || name[prefix.size()] == '-')) {
                    files.push_back(item.path());
                    return;
                }
            }
        };
        collect(l0_ids, fixture.l0_files);
        collect(upper_ids, fixture.upper_files);
        collect(lower_ids, fixture.lower_files);
    }
    Require(fixture.l0_files.size() >= 8 && fixture.upper_files.size() >= 28 &&
            fixture.lower_files.size() >= (eligible ? 12u : 8u), "source artifacts missing");
    return fixture;
}

void CheckPoint(axiom::Database& db, size_t index) {
    std::error_code error;
    std::vector<uint8_t> value;
    const auto key = Key(index);
    Require(db.Get(key.data(), key.size(), value, error) && !error &&
            value == Value(index, Winner(index)), "Get lost the newest version");
}

void CheckScan(axiom::Database& db, size_t start, size_t count) {
    std::error_code error;
    std::vector<axiom::Database::ScanRecord> rows;
    const auto key = Key(start);
    Require(db.Scan(key.data(), key.size(), count, rows, error) && !error && rows.size() == count,
            "scan failed or lost rows");
    for (size_t i = 0; i < count; ++i) {
        const auto expected = Key(start + i);
        Require(std::equal(rows[i].key.begin(), rows[i].key.end(), expected.begin(), expected.end()) &&
                rows[i].value == Value(start + i, Winner(start + i)),
                "scan changed ordering, uniqueness or newest value");
    }
}

void CheckFiles(const std::vector<std::filesystem::path>& files, bool exist, const char* message) {
    for (const auto& file : files) Require(std::filesystem::exists(file) == exist, message);
}

void CheckCompletion(const std::filesystem::path& directory, bool eligible) {
    const auto fixture = Prepare(directory, eligible);
    {
        axiom::Database db(Config(directory));
        std::atomic<bool> done{false}, okay{true};
        std::atomic<size_t> observations{0};
        std::thread reader([&] {
            try {
                do {
                    for (const auto index : {size_t{0}, kL0Keys - 1, kL0Keys,
                                             kUpperKeys - 1, kUpperKeys, kLargeKeys - 1})
                        CheckPoint(db, index);
                    CheckScan(db, kL0Keys - 8, 16);
                    CheckScan(db, kUpperKeys - 8, 16);
                    observations.fetch_add(1);
                } while (!done.load(std::memory_order_acquire));
            } catch (const std::exception& e) {
                std::cerr << e.what() << '\n';
                okay.store(false);
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while ((db.GetExactCohortCarryCount() == 0 || !db.CompactionQuiescent()) &&
               std::chrono::steady_clock::now() < deadline && okay.load())
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(okay.load() && observations.load() != 0, "concurrent reader checks failed");
        Require(db.CompactionQuiescent() && db.GetExactCohortCarryCount() == 1,
                "lookahead did not complete exactly one carry");
        Require(db.GetExactCarryLargestCommittedSourceTier() == (eligible ? 2u : 1u),
                "wrong carry actually committed");
        Require(eligible ? db.GetExactCarryLookaheadDecisionCount() > 0
                         : db.GetExactCarryLookaheadDecisionCount() == 0,
                "lookahead decision ignored higher-cohort eligibility");
        auto* map = db.GetTRLMap();
        Require(map->GetLevelPackedEntryCount(1) == 0 && map->GetLevelPackedEntryCount(5) == 0,
                "selected L0 or upper source routes survived");
        Require(eligible
                    ? map->GetLevelPackedEntryCount(2) == 0 &&
                      map->GetLevelPackedEntryCount(3) == kLargeKeys
                    : map->GetLevelPackedEntryCount(2) == 2 * kLargeKeys + kUpperKeys &&
                      map->GetLevelPackedEntryCount(3) == 0,
                "route conservation differs from the selected carry");
        const auto memory = db.GetRouteTransientMemoryStats();
        Require(memory.gate_reserved_live_bytes == 0 && memory.gate_reserved_peak_bytes <= kRouteLimit,
                "lookahead changed route transient bounds or leaked reservations");
        CheckScan(db, 0, kLargeKeys);
        db.Shutdown();
    }
    CheckFiles(fixture.l0_files, false, "selected L0 artifacts survived");
    CheckFiles(fixture.upper_files, false, "selected upper artifacts survived");
    CheckFiles(fixture.lower_files, !eligible, "higher-cohort source ownership changed incorrectly");
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLargeKeys);
    reopened.Shutdown();
}

void CheckCrash(const std::filesystem::path& directory) {
    const auto fixture = Prepare(directory, true);
    const pid_t child = ::fork();
    Require(child >= 0, "cannot fork crash fixture");
    if (child == 0) {
        ::setenv("AXIOM_CRASH_AFTER_UPPER_FUSION_SEAL", "1", 1);
        axiom::Database db(Config(directory));
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
        ::_exit(89);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 88,
            "larger carry did not reach its durable-seal crash point");
    // The hook is source_fusion-only. Ordinary L0 promotion must have completed
    // before this crash: this also rejects accidentally crashing the small carry.
    CheckFiles(fixture.l0_files, false, "crash happened before ordinary L0 promotion retired its inputs");
    CheckFiles(fixture.upper_files, true, "crash prematurely retired an upper carry source");
    CheckFiles(fixture.lower_files, true, "crash prematurely retired a lower carry source");
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLargeKeys);
    for (const auto index : {size_t{0}, kL0Keys, kUpperKeys, kLargeKeys - 1}) CheckPoint(reopened, index);
    reopened.Shutdown();
}
}  // namespace

int main() {
    ::setenv("AXIOM_FUSE_UPPER_COHORTS", "0", 1);
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "1", 1);
    ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    std::string name = (std::filesystem::temp_directory_path() / "axiom-carry-lookahead-XXXXXX").string();
    const char* created = ::mkdtemp(name.data());
    if (!created) return 1;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    try {
        CheckCompletion(directory / "larger", true);
        CheckCompletion(directory / "ineligible-higher", false);
        CheckCrash(directory / "crash");
    } catch (const std::exception& e) {
        std::cerr << "exact carry lookahead: " << e.what() << '\n';
        return 1;
    }
    std::cout << "larger carry lookahead, immediate fallback, Get/Scan, retirement and crash recovery passed\n";
    return 0;
}
