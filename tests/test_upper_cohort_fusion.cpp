#include "bucket_id_allocator.h"
#include "compaction.h"
#include "compaction_cohort_order.h"
#include "database.h"
#include "flush.h"
#include "sorted_run_reader.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
// Wall-clock limits for waits that poll until background work settles and
// then require the settled state. Debug ASan/UBSan builds run this test about
// ten times slower (24 s alone against 2.4 s release on 2026-11-03), and past
// 30 s when sharing the CPU with other sanitizer tests; no check changes.
#if defined(__SANITIZE_ADDRESS__)
constexpr auto kSettle = 90s;
constexpr auto kPrepare = 15s;
#else
constexpr auto kSettle = 30s;
constexpr auto kPrepare = 5s;
#endif
constexpr size_t kLowerKeys = 65536;
constexpr size_t kUpstreamKeys = 4096;
constexpr size_t kOtherL0Keys = 128;
constexpr size_t kActiveKey = 42;
constexpr uint64_t kRouteLimit = 8ULL << 20;
bool exact_carry_test = false;
size_t LowerRunCount() { return exact_carry_test ? 3u : 4u; }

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
    // Exercise both ordinary borrowed records and the spanning-reader path.
    std::vector<uint8_t> value(index % 8192 == 0 ? 9000 : 72, generation);
    const auto key = Key(index);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}

uint8_t WinningGeneration(size_t index, bool l0_fusion = false,
                          bool active_override = false) {
    if (active_override && index == kActiveKey) return 14;
    if (l0_fusion && index < kOtherL0Keys) return 13;
    return index < kUpstreamKeys ? 12 : 4;
}

axiom::DatabaseConfig Config(const std::filesystem::path& directory) {
    axiom::DatabaseConfig config;
    config.data_directory = directory.string();
    config.size_tiered = true;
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
    return config;
}

std::vector<axiom::TRLMap::LevelConfig> Levels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = 20;
        cfg.lookaheadBits = 12;
        cfg.valueBits = value_bits;
        cfg.valueMin = lo;
        cfg.valueMax = hi;
        levels.push_back(cfg);
    };
    add(1, 0, 1);
    add(1, 2, 3);
    add(2, 4, 7);     // original K=4, physical IDs 4..11
    add(1, 12, 13);   // original K=2, physical IDs 12..19
    add(0, 20, 20);   // stable bottom, physical IDs 20..22
    return levels;
}

std::vector<std::pair<uint32_t, uint32_t>> Ranges() {
    return {{0, 3}, {23, 30}, {4, 11}, {12, 19}, {20, 22}};
}

std::vector<std::filesystem::path> Prepare(const std::filesystem::path& directory) {
    Require(std::filesystem::create_directory(directory), "cannot create fixture");
    {
        axiom::Database empty(Config(directory));
        empty.Shutdown();
    }
    {
        axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
        // Prepare one append-only physical front tier. Reopen derives logical
        // [L0,8,4,2,1] from this authoritative log, just as after a crash
        // between AddLevel and layout.meta publication.
        auto upstream_level = Levels().front();
        upstream_level.valueBits = 3;
        upstream_level.valueMin = 23;
        upstream_level.valueMax = 30;
        Require(map.AddLevel(upstream_level), "cannot append full upstream tier");
        map.SetInsertDeltaCap(0);
        axiom::BucketIdAllocator allocator(directory.string(), 30, Ranges());
        std::error_code error;
        Require(allocator.Load(error) && !error, "cannot load empty allocator");
        uint64_t sequence = 1;
        for (uint8_t generation = 1; generation <= 12; ++generation) {
            if (exact_carry_test && generation == 1) continue;
            const bool upstream = generation > 4;
            const size_t count = upstream ? kUpstreamKeys : kLowerKeys;
            const std::string id = allocator.AllocateBucketInTier(
                upstream ? 1 : 2, error, upstream ? 8 : 4);
            Require(!id.empty() && !error, "cannot allocate source run");
            map.NotifyBucketCreated(static_cast<uint16_t>(allocator.ParseBucketId(id)));
            axiom::Memtable memtable(16u << 20, 96);
            const uint64_t min_sequence = sequence;
            for (size_t index = count; index-- > 0;) {
                const auto key = Key(index);
                const auto value = Value(index, generation);
                Require(memtable.Put(key.data(), key.size(), value.data(), value.size(),
                                     sequence++) == axiom::Memtable::PutResult::kInserted,
                        "fixture memtable rejected key");
            }
            const auto metadata = axiom::FlushMemtables(
                {&memtable}, id, directory.string(), 16, 16, 3, &map, error,
                nullptr, true);
            Require(metadata.has_value() && !error, "fixture flush failed");
            // Real concurrent producers have overlapping operation-sequence
            // envelopes even though min_seq and max_seq both order the runs
            // identically. This rejects an overstrict envelope-disjointness
            // eligibility guard while preserving newest-run correctness.
            Require(allocator.RegisterCompactedRun(allocator.ParseBucketId(id),
                    min_sequence > 64 ? min_sequence - 64 : min_sequence,
                    sequence - 1, error) && !error,
                    "fixture source registration failed");
        }
        Require(map.GetLevelPackedEntryCount(5) == 8 * kUpstreamKeys &&
                map.GetLevelPackedEntryCount(2) == LowerRunCount() * kLowerKeys,
                "fixture lost cross-run duplicate routes");
    }
    std::vector<std::filesystem::path> source_files;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const std::string name = item.path().filename().string();
        for (uint32_t id : {4u, 5u, 6u, 7u, 23u, 24u, 25u, 26u, 27u, 28u, 29u, 30u}) {
            const std::string prefix = "bucket-" + std::to_string(id);
            if (name.compare(0, prefix.size(), prefix) == 0 &&
                name.size() > prefix.size() &&
                (name[prefix.size()] == '.' || name[prefix.size()] == '-')) {
                source_files.push_back(item.path());
                break;
            }
        }
    }
    Require(source_files.size() >= (LowerRunCount() + 8) * 4, "fixture source witnesses missing");
    return source_files;
}

void CheckPoint(axiom::Database& database, size_t index, bool l0_fusion = false,
                bool active_override = false) {
    std::error_code error;
    std::vector<uint8_t> value;
    const auto key = Key(index);
    Require(database.Get(key.data(), key.size(), value, error) && !error,
            "lookup lost a key across fused source transition");
    Require(value == Value(index, WinningGeneration(index, l0_fusion, active_override)),
            "lookup returned an old version across fused source transition");
}

void CheckScan(axiom::Database& database, size_t start, size_t count,
               bool l0_fusion = false, bool active_override = false) {
    std::error_code error;
    std::vector<axiom::Database::ScanRecord> rows;
    const auto key = Key(start);
    Require(database.Scan(key.data(), key.size(), count, rows, error) && !error,
            "scan failed across fused source transition");
    Require(rows.size() == count, "scan lost keys across fused source transition");
    for (size_t i = 0; i < count; ++i) {
        const auto expected_key = Key(start + i);
        Require(std::equal(rows[i].key.begin(), rows[i].key.end(),
                           expected_key.begin(), expected_key.end()),
                "scan key order/uniqueness changed");
        Require(rows[i].value == Value(start + i,
                    WinningGeneration(start + i, l0_fusion, active_override)),
                "scan returned an old version across fused source transition");
    }
}

void CheckArithmetic() {
    auto order = [](std::initializer_list<std::pair<uint64_t, uint64_t>> runs) {
        axiom::CompactionCohortOrder result;
        for (const auto& run : runs) result.Observe(run.first, run.second);
        return result;
    };
    const auto empty = order({});
    const auto lower = order({{1990, 2990}, {2950, 4000}});
    const auto upper = order({{3949, 5000}, {4990, 6000}});
    const auto destination = order({{0, 1000}, {900, 2000}});
    Require(axiom::CompactionFusionPreservesRecency(lower, upper, destination),
            "normal 51-operation envelope overlap rejected despite ordered run ranks");
    Require(axiom::CompactionFusionPreservesRecency(lower, upper, empty),
            "empty destination rejected ordered cohorts");
    Require(!axiom::CompactionFusionPreservesRecency(
                order({{100, 300}, {200, 400}}),
                order({{150, 500}, {600, 700}}), empty),
            "interleaved min-sequence merge ranks were accepted");
    Require(!axiom::CompactionFusionPreservesRecency(
                order({{100, 800}, {200, 400}}),
                order({{300, 700}, {400, 900}}), empty),
            "interleaved max-sequence read ranks were accepted");
    Require(!axiom::CompactionFusionPreservesRecency(lower, upper,
                order({{1950, 3100}})),
            "destination read rank interleaved with selected sources");
    Require(!axiom::CompactionFusionPreservesRecency(
                order({{100, 300}}), order({{100, 500}}), empty) &&
            !axiom::CompactionFusionPreservesRecency(
                order({{100, 500}}), order({{300, 500}}), empty) &&
            !axiom::CompactionFusionPreservesRecency(empty, upper, empty) &&
            !axiom::CompactionFusionPreservesRecency(lower, empty, empty) &&
            !axiom::CompactionFusionPreservesRecency(
                order({{300, 100}}), upper, empty),
            "empty, tied or invalid cohort ranks were accepted");
    Require(!axiom::UpperCompactionFusionFits(0, 100, 4) &&
            !axiom::UpperCompactionFusionFits(1, 100, 0) &&
            axiom::UpperCompactionFusionFits(25, 100, 4) &&
            !axiom::UpperCompactionFusionFits(26, 100, 4) &&
            axiom::UpperCompactionFusionFits(UINT64_MAX / 8, UINT64_MAX, 8),
            "fusion byte-bound arithmetic is incorrect");
    constexpr size_t page = 4096;
    for (size_t ordinary = 1; ordinary <= 16; ++ordinary) {
        for (size_t fused = ordinary; fused <= 64; ++fused) {
            for (size_t chunk : {page, 3 * page, size_t{1} << 20}) {
                const size_t actual = axiom::UpperCompactionFusionReadChunkBytes(
                    ordinary, fused, chunk);
                Require(actual % page == 0, "fused chunk lost direct-I/O alignment");
                Require(actual * fused + page <= ordinary * chunk,
                        "fused readers/tournament exceed ordinary payload allowance");
                Require(actual == 0 || actual >= page, "fused chunk below one page");
                if (actual != 0) {
                    Require(axiom::SortedRunReader::ResidentBufferBytes(true, actual) *
                                fused + page <=
                            axiom::SortedRunReader::ResidentBufferBytes(true, chunk) * ordinary,
                            "prefetch payloads exceed ordinary reader allowance");
                }
            }
        }
    }
    Require(axiom::UpperCompactionFusionReadChunkBytes(0, 8, page) == 0 &&
            axiom::UpperCompactionFusionReadChunkBytes(8, 7, 3 * page) == 0 &&
            axiom::UpperCompactionFusionReadChunkBytes(8, 8, page) == 0 &&
            axiom::UpperCompactionFusionReadChunkBytes(4, 12, page + 1) == 0,
            "invalid fusion chunk plan was accepted");
    Require(axiom::UpperCompactionFusionReadChunkBytes(3, 3, 3 * page) == 2 * page,
            "equal-count grouping lost its already funded reader allowance");
    const size_t huge = std::numeric_limits<size_t>::max() & ~(page - 1);
    const size_t result = axiom::UpperCompactionFusionReadChunkBytes(16, 64, huge);
    Require(result != 0 && result < huge && result % page == 0,
            "fusion chunk arithmetic overflowed");
}

void CheckCompleteFusion(const std::filesystem::path& directory) {
    const auto sources = Prepare(directory);
    const uint64_t weighted_before = axiom::WeightedCompactionReaderRangeCount();
    {
        axiom::Database database(Config(directory));
        std::atomic<bool> done{false};
        std::atomic<bool> readers_ok{true};
        std::atomic<size_t> observations{0};
        std::thread reader([&] {
            try {
                while (!done.load(std::memory_order_acquire)) {
                    CheckPoint(database, 0);
                    CheckPoint(database, kUpstreamKeys - 1);
                    CheckPoint(database, kUpstreamKeys);
                    CheckPoint(database, kLowerKeys - 1);
                    CheckScan(database, kUpstreamKeys - 16, 32);
                    Require(database.GetRouteTransientMemoryStats().gate_reserved_live_bytes <=
                                kRouteLimit, "fusion exceeded ordinary route allowance");
                    observations.fetch_add(1, std::memory_order_relaxed);
                }
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                readers_ok.store(false, std::memory_order_release);
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + kSettle;
        while ((database.GetUpperCohortFusionCount() == 0 ||
                !database.CompactionQuiescent()) &&
               std::chrono::steady_clock::now() < deadline && readers_ok.load())
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(readers_ok.load() && observations.load() != 0,
                "concurrent fused reads/scans were not verified");
        Require(database.GetUpperCohortFusionCount() == 1 && database.CompactionQuiescent(),
                "full upper cohorts did not execute exactly one opportunistic fusion");
        Require(database.GetExactCohortCarryCount() == static_cast<uint64_t>(exact_carry_test),
                "exact-K fixture did not execute its separately enabled carry path");
        Require(exact_carry_test
                    ? axiom::WeightedCompactionReaderRangeCount() > weighted_before
                    : axiom::WeightedCompactionReaderRangeCount() == weighted_before,
                "weighted readers were skipped for exact-K or changed full+full policy");
        const auto stats = database.GetRouteTransientMemoryStats();
        Require(stats.gate_reserved_live_bytes == 0 && stats.gate_reserved_peak_bytes != 0 &&
                stats.gate_reserved_peak_bytes <= kRouteLimit,
                "fused route memory leaked or exceeded its ordinary 8 MiB floor");
        auto* map = database.GetTRLMap();
        Require(map->GetLevelPackedEntryCount(2) == 0 &&
                map->GetLevelPackedEntryCount(5) == 0 &&
                map->GetLevelPackedEntryCount(3) == kLowerKeys,
                "fused route counts did not conserve exact source ownership");
        const auto layout = map->GetLevelLayout();
        Require(layout.size() == 6 && layout[2].cfg.valueBits == 2 &&
                layout[3].cfg.valueBits == 1 && layout[4].cfg.valueBits == 0 &&
                layout[5].cfg.valueBits == 3,
                "fusion changed the physical route value class or geometry");
        Require(map->MinLiveKnownBits(3) >= map->ContractKeffForLevel(3, kLowerKeys, {}),
                "carry weakened the ordinary global fingerprint contract");
        CheckScan(database, 0, kLowerKeys);
        database.Shutdown();
    }
    for (const auto& source : sources)
        Require(!std::filesystem::exists(source), "fused source artifact survived terminal retirement");
    axiom::BucketIdAllocator allocator(directory.string(), 30, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error &&
            allocator.GetCompleteRunsInTier(1).empty() &&
            allocator.GetCompleteRunsInTier(2).empty() &&
            allocator.GetCompleteRunsInTier(3).size() == 1,
            "fused source IDs or destination admission were not committed");
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLowerKeys);
    reopened.Shutdown();
}

void CheckSealedCrashRecovery(const std::filesystem::path& directory) {
    const auto sources = Prepare(directory);
    const pid_t child = ::fork();
    Require(child >= 0, "cannot fork crash fixture");
    if (child == 0) {
        ::setenv("AXIOM_CRASH_AFTER_UPPER_FUSION_SEAL", "1", 1);
        axiom::Database database(Config(directory));
        const auto deadline = std::chrono::steady_clock::now() + kSettle;
        while (std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ::_exit(89);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == 88, "fused durable-seal crash point was not reached");
    for (const auto& source : sources)
        Require(std::filesystem::exists(source),
                "fusion discarded a durable source generation before terminal commit");
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLowerKeys);
    for (size_t index : {size_t{0}, kUpstreamKeys - 1, kUpstreamKeys, kLowerKeys - 1})
        CheckPoint(reopened, index);
    reopened.Shutdown();
}

struct L0Fixture {
    std::vector<std::filesystem::path> sources;
    std::vector<std::filesystem::path> other_generation;
    uint64_t other_min_sequence = 0;
    uint64_t other_max_sequence = 0;
};

L0Fixture PrepareL0(const std::filesystem::path& directory, bool coalesced = false,
                    bool recovered_partial = false) {
    Require(std::filesystem::create_directory(directory), "cannot create L0 fixture");
    {
        axiom::Database empty(Config(directory));
        empty.Shutdown();
    }
    uint32_t other_id = UINT32_MAX;
    L0Fixture fixture;
    {
        axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
        map.SetInsertDeltaCap(0);
        axiom::BucketIdAllocator allocator(directory.string(), 22,
            {{0, 3}, {4, 11}, {12, 19}, {20, 22}});
        std::error_code error;
        Require(allocator.Load(error) && !error, "cannot load L0 fixture allocator");
        uint64_t sequence = 1;
        auto write = [&](uint8_t value_generation, size_t count,
                         int l0_generation, uint32_t slot, uint32_t span = 1) {
            const uint64_t min_sequence = sequence > 64 ? sequence - 64 : sequence;
            const uint64_t max_sequence = sequence + count - 1;
            const std::string id = l0_generation < 0
                ? allocator.AllocateBucketInTier(1, error, 4)
                : allocator.AllocateForL0(min_sequence, max_sequence,
                    static_cast<uint64_t>(l0_generation), slot, span, 2, 2, error);
            Require(!id.empty() && !error, "cannot allocate L0 fixture run");
            const uint32_t number = allocator.ParseBucketId(id);
            map.NotifyBucketCreated(static_cast<uint16_t>(number));
            axiom::Memtable memtable(16u << 20, 96);
            for (size_t index = count; index-- > 0;) {
                const auto key = Key(index);
                const auto value = Value(index, value_generation);
                Require(memtable.Put(key.data(), key.size(), value.data(), value.size(),
                                     sequence++) == axiom::Memtable::PutResult::kInserted,
                        "L0 fixture memtable rejected key");
            }
            const auto metadata = axiom::FlushMemtables(
                {&memtable}, id, directory.string(), 16, 16, 3, &map, error,
                nullptr, true);
            Require(metadata.has_value() && !error, "L0 fixture flush failed");
            if (l0_generation < 0) {
                Require(allocator.RegisterCompactedRun(number, min_sequence, max_sequence,
                            error) && !error, "L0 fixture lower registration failed");
            } else {
                allocator.NotifyL0Complete(number);
            }
            return number;
        };
        for (uint8_t generation = exact_carry_test ? 2 : 1; generation <= 4; ++generation)
            write(generation, kLowerKeys, -1, 0);
        // Consume generation 1 (physical level 1), not the default L0 level
        // zero. The newer generation 2 wraps onto level zero and must survive.
        if (recovered_partial) {
            // Recovery has no pre-crash MemtableSet that can ever publish the
            // missing slot zero. Keep its original durable suffix identity;
            // startup must close scheduling coverage without changing its age.
            write(12, kUpstreamKeys, 1, 1);
        } else if (coalesced) {
            write(12, kUpstreamKeys, 1, 0, 2);
        } else {
            write(11, kUpstreamKeys, 1, 0);
            write(12, kUpstreamKeys, 1, 1);
        }
        // A distinct generation has one completed physical run. Recovery
        // closes its missing scheduling slot, so it promotes independently
        // after the older selected generation and must retain its newer rank.
        // The active memtable remains separate: neither merge may flush it.
        fixture.other_min_sequence = sequence > 64 ? sequence - 64 : sequence;
        fixture.other_max_sequence = sequence + kOtherL0Keys - 1;
        other_id = write(13, kOtherL0Keys, 2, 0);
        Require(map.GetLevelPackedEntryCount(1) ==
                    ((coalesced || recovered_partial) ? 1 : 2) * kUpstreamKeys &&
                map.GetLevelPackedEntryCount(0) == kOtherL0Keys &&
                map.GetLevelPackedEntryCount(2) == LowerRunCount() * kLowerKeys,
                "L0 fixture did not preserve both generation witnesses");
    }
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
        const std::string name = item.path().filename().string();
        for (uint32_t id : {2u, 3u, 4u, 5u, 6u, 7u, other_id}) {
            const std::string prefix = "bucket-" + std::to_string(id);
            if (name.compare(0, prefix.size(), prefix) == 0 &&
                name.size() > prefix.size() &&
                (name[prefix.size()] == '.' || name[prefix.size()] == '-')) {
                (id == other_id ? fixture.other_generation : fixture.sources)
                    .push_back(item.path());
                break;
            }
        }
    }
    Require(fixture.sources.size() >=
                (LowerRunCount() + ((coalesced || recovered_partial) ? 1 : 2)) * 4 &&
            fixture.other_generation.size() >= 4,
            "L0 fixture source artifacts missing");
    return fixture;
}

uint32_t CheckRecoveredYoungerPromotion(axiom::Database& database,
                                        const L0Fixture& fixture) {
    const auto runs = database.GetBucketIdAllocator()->GetCompleteRunsInTier(1);
    const auto promoted = std::find_if(runs.begin(), runs.end(), [&](const auto& run) {
        return run.min_seq == fixture.other_min_sequence &&
               run.max_seq == fixture.other_max_sequence;
    });
    Require(promoted != runs.end(),
            "closed younger L0 cohort lost its independently published recency");
    for (const auto& source : fixture.other_generation)
        Require(!std::filesystem::exists(source),
                "independently promoted younger L0 source was not retired");
    return promoted->id;
}

void CheckRecoveredPartialL0(const std::filesystem::path& directory) {
    (void)PrepareL0(directory, false, true);
    {
        axiom::Database database(Config(directory));
        auto oldest_live = [&] {
            const auto runs = database.GetBucketIdAllocator()->GetCompleteRunsInTier(0);
            return std::any_of(runs.begin(), runs.end(), [](const auto& run) {
                return run.generation_seq == 1;
            });
        };
        const auto deadline = std::chrono::steady_clock::now() + kSettle;
        // The older suffix contains the same keys as the newer generation.
        // Checking both sides of that overlap catches a falsely newer merge
        // rank and a whole-level reset that accidentally retires other values.
        do {
            CheckPoint(database, 0, true);
            CheckPoint(database, kOtherL0Keys, true);
            CheckPoint(database, kUpstreamKeys, true);
            CheckScan(database, kOtherL0Keys - 16, 32, true);
            if (!oldest_live() && database.CompactionQuiescent()) break;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        Require(!oldest_live() && database.CompactionQuiescent(),
                "recovered partial oldest L0 cohort never became retireable");
        Require(database.GetTRLMap()->GetLevelPackedEntryCount(1) == 0,
                "recovered oldest L0 routes survived retirement");
        CheckScan(database, 0, kLowerKeys, true);
        // Continue writing only after retirement. Startup closes the old
        // cohort; it must not depend on a new memtable filling its missing slot.
        const auto key = Key(kActiveKey);
        const auto value = Value(kActiveKey, 14);
        Require(!database.Put(key.data(), key.size(), value.data(), value.size()),
                "cannot write after recovered partial cohort retirement");
        CheckPoint(database, kActiveKey, true, true);
        CheckScan(database, 0, kLowerKeys, true, true);
        database.Shutdown();
    }
    axiom::Database reopened(Config(directory));
    CheckPoint(reopened, kActiveKey, true, true);
    CheckPoint(reopened, kOtherL0Keys, true, true);
    CheckScan(reopened, 0, kLowerKeys, true, true);
    reopened.Shutdown();
}

void CheckDiskOnlyL0Fusion(const std::filesystem::path& directory) {
    const L0Fixture fixture = PrepareL0(directory);
    {
        axiom::Database database(Config(directory));
        const auto active_key = Key(kActiveKey);
        const auto active_value = Value(kActiveKey, 14);
        Require(!database.Put(active_key.data(), active_key.size(),
                              active_value.data(), active_value.size()),
                "cannot install live memtable fallback");
        // Startup prepares one spare independently of the disk-only merge.
        // Taking the baseline before that owner exists races a legitimate
        // 1 -> 2 reservation transition and calls it compaction growth. Wait
        // for the named owner, not a sleep or a looser memory ceiling; retain
        // exact equality and high-water checks throughout the actual fixture.
        const auto prepare_deadline = std::chrono::steady_clock::now() + kPrepare;
        while (database.GetMemtableMemoryStats().prepared_sets == 0 &&
               std::chrono::steady_clock::now() < prepare_deadline)
            std::this_thread::sleep_for(1ms);
        const auto owners = database.GetMemtableMemoryStats();
        Require(owners.active_sets == 1 && owners.prepared_sets == 1 &&
                owners.immutable_sets == 0, "startup memtable owners did not settle");
        const auto before = database.GetMemtablePipelineStats();
        Require(before.live_reservations == 2 && before.peak_live_reservations == 2 &&
                before.current_reserved_bytes == 2 * before.minimum_set_reservation_bytes &&
                before.peak_reserved_bytes == before.current_reserved_bytes,
                "disk-only fixture acquired an unexpected startup memtable owner");
        std::atomic<bool> done{false}, readers_ok{true};
        std::atomic<size_t> observations{0};
        std::thread reader([&] {
            try {
                do {
                    CheckPoint(database, kActiveKey, true, true);
                    CheckPoint(database, kOtherL0Keys, true, true);
                    CheckPoint(database, kUpstreamKeys, true, true);
                    CheckScan(database, kOtherL0Keys - 16, 32, true, true);
                    const auto memory = database.GetMemtablePipelineStats();
                    if (memory.immutable_sets != 0 || memory.queued_sets != 0 ||
                        memory.live_reservations != before.live_reservations ||
                        memory.current_reserved_bytes != before.current_reserved_bytes)
                        std::cerr << "[fusion-memory] immutable=" << memory.immutable_sets
                                  << " queued=" << memory.queued_sets
                                  << " reservations=" << before.live_reservations
                                  << "->" << memory.live_reservations
                                  << " bytes=" << before.current_reserved_bytes
                                  << "->" << memory.current_reserved_bytes
                                  << " prepared=" << database.GetMemtableMemoryStats().prepared_sets << '\n';
                    Require(memory.immutable_sets == 0 && memory.queued_sets == 0 &&
                            memory.live_reservations == before.live_reservations &&
                            memory.current_reserved_bytes == before.current_reserved_bytes,
                            "disk-only fusion pinned or flushed a memtable");
                    observations.fetch_add(1, std::memory_order_relaxed);
                } while (!done.load(std::memory_order_acquire));
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                readers_ok.store(false, std::memory_order_release);
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + kSettle;
        while ((database.GetUpperCohortFusionCount() == 0 ||
                !database.CompactionQuiescent()) &&
               std::chrono::steady_clock::now() < deadline && readers_ok.load())
            std::this_thread::sleep_for(1ms);
        done.store(true, std::memory_order_release);
        reader.join();
        Require(readers_ok.load() && observations.load() != 0,
                "disk-only fusion concurrent fallback/read/scan checks failed");
        Require(database.GetUpperCohortFusionCount() == 1 && database.CompactionQuiescent() &&
                database.GetFusedL0PromotionCount() == 0,
                "disk-only generation was not fused exactly once");
        Require(database.GetExactCohortCarryCount() == static_cast<uint64_t>(exact_carry_test),
                "disk-only L0 fixture did not execute the exact-K carry path");
        const auto memory = database.GetMemtablePipelineStats();
        Require(memory.peak_immutable_sets == 0 && memory.peak_live_reservations ==
                    before.peak_live_reservations &&
                memory.peak_reserved_bytes == before.peak_reserved_bytes,
                "disk-only fusion grew the memtable pipeline high-water mark");
        const auto route = database.GetRouteTransientMemoryStats();
        Require(route.gate_reserved_live_bytes == 0 && route.gate_reserved_peak_bytes > 0 &&
                route.gate_reserved_peak_bytes <= kRouteLimit,
                "L0 fusion exceeded the ordinary transient route ceiling");
        const auto* map = database.GetTRLMap();
        Require(map->GetLevelPackedEntryCount(1) == 0 &&
                map->GetLevelPackedEntryCount(0) == 0 &&
                map->GetLevelPackedEntryCount(2) == kOtherL0Keys &&
                map->GetLevelPackedEntryCount(3) == kLowerKeys,
                "L0 fusion or separate younger promotion lost route conservation");
        const uint32_t promoted = CheckRecoveredYoungerPromotion(database, fixture);
        const auto layout = map->GetLevelLayout();
        Require(layout.size() == 5 && layout[0].cfg.valueBits == 1 &&
                layout[1].cfg.valueBits == 1 && layout[2].cfg.valueBits == 2 &&
                layout[3].cfg.valueBits == 1 && layout[4].cfg.valueBits == 0,
                "disk-only fusion changed physical TRL geometry");
        const std::string reused_prefix = "bucket-" + std::to_string(promoted);
        for (const auto& source : fixture.sources) {
            const std::string name = source.filename().string();
            // The separately registered younger output may reuse a retired
            // lower ID and its payload filenames, but never its old marker.
            if (source.extension() != ".marker" &&
                name.compare(0, reused_prefix.size(), reused_prefix) == 0 &&
                name.size() > reused_prefix.size() &&
                (name[reused_prefix.size()] == '.' ||
                 name[reused_prefix.size()] == '-')) continue;
            Require(!std::filesystem::exists(source), "selected L0 source was not retired");
        }
        CheckScan(database, 0, kLowerKeys, true, true);
        database.Shutdown();
    }
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLowerKeys, true, true);
    reopened.Shutdown();
}

void CheckL0SealedCrashRecovery(const std::filesystem::path& directory) {
    const L0Fixture fixture = PrepareL0(directory);
    const pid_t child = ::fork();
    Require(child >= 0, "cannot fork L0 crash fixture");
    if (child == 0) {
        ::setenv("AXIOM_CRASH_AFTER_UPPER_FUSION_SEAL", "1", 1);
        axiom::Database database(Config(directory));
        const auto deadline = std::chrono::steady_clock::now() + kSettle;
        while (std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ::_exit(89);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == 88, "L0 fused durable-seal crash point was not reached");
    for (const auto* files : {&fixture.sources, &fixture.other_generation})
        for (const auto& source : *files)
            Require(std::filesystem::exists(source),
                    "L0 fused seal discarded a source or an unclaimed generation");
    axiom::Database reopened(Config(directory));
    CheckScan(reopened, 0, kLowerKeys, true, false);
    CheckPoint(reopened, 0, true, false);
    CheckPoint(reopened, kOtherL0Keys, true, false);
    reopened.Shutdown();
}

void CheckCoalescedL0Declined(const std::filesystem::path& directory) {
    const L0Fixture fixture = PrepareL0(directory, true);
    axiom::Database database(Config(directory));
    const auto deadline = std::chrono::steady_clock::now() + kSettle;
    while (!database.CompactionQuiescent() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    Require(database.CompactionQuiescent() && database.GetUpperCohortFusionCount() == 0,
            "coalesced L0 input was accepted by disk-only full-ID fusion");
    Require(database.GetTRLMap()->GetLevelPackedEntryCount(1) == 0 &&
            database.GetTRLMap()->GetLevelPackedEntryCount(0) == 0 &&
            database.GetTRLMap()->GetLevelPackedEntryCount(2) ==
                kOtherL0Keys + (exact_carry_test ? 0 : kUpstreamKeys) &&
            database.GetTRLMap()->GetLevelPackedEntryCount(3) == kLowerKeys,
            "coalesced input or younger promotion violated route conservation");
    (void)CheckRecoveredYoungerPromotion(database, fixture);
    CheckScan(database, 0, kLowerKeys, true, false);
    database.Shutdown();
}

void CheckFullCohortNotCarried(const std::filesystem::path& directory) {
    // Exact-K must not silently fall back to the former K+1 composition.
    // Seed all four lower runs, then enable ONLY the carry scheduler.
    exact_carry_test = false;
    (void)Prepare(directory);
    exact_carry_test = true;
    axiom::Database database(Config(directory));
    const auto deadline = std::chrono::steady_clock::now() + kSettle;
    while (!database.CompactionQuiescent() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    Require(database.CompactionQuiescent() && database.GetExactCohortCarryCount() == 0 &&
            database.GetUpperCohortFusionCount() == 0,
            "exact-K scheduler consumed a full+full K+1 cohort");
    CheckScan(database, 0, kLowerKeys);
    database.Shutdown();
}

} // namespace

int main(int argc, char** argv) {
    exact_carry_test = argc == 2 && std::string(argv[1]) == "--exact-carry";
    ::setenv("AXIOM_FUSE_UPPER_COHORTS", exact_carry_test ? "0" : "1", 1);
    ::setenv("AXIOM_EXACT_COHORT_CARRY", exact_carry_test ? "1" : "0", 1);
    ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    std::string template_path = (std::filesystem::temp_directory_path() /
                                 "axiom-upper-cohort-fusion-XXXXXX").string();
    char* created = ::mkdtemp(template_path.data());
    if (created == nullptr) return 1;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } cleanup{directory};
    try {
        CheckArithmetic();
        CheckCompleteFusion(directory / "complete");
        CheckSealedCrashRecovery(directory / "crash");
        CheckDiskOnlyL0Fusion(directory / "l0-complete");
        CheckL0SealedCrashRecovery(directory / "l0-crash");
        CheckCoalescedL0Declined(directory / "l0-coalesced-declined");
        CheckRecoveredPartialL0(directory / "l0-recovered-partial");
        if (exact_carry_test) CheckFullCohortNotCarried(directory / "full-cohort-declined");
    } catch (const std::exception& error) {
        std::cerr << "upper-cohort fusion: " << error.what() << '\n';
        return 1;
    }
    std::cout << "upper-cohort fusion bounds, overwrites, concurrent readers/scans, "
                 "retirement, disk-only L0 ownership/memory fallback and "
                 "sealed-crash recovery passed\n";
    return 0;
}
