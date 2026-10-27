#include "trl_map.h"
#include "handle_table.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {
using Map = axiom::TRLMap;
using Result = Map::RegenerationCapacityResult;
using Runs = std::array<std::vector<uint64_t>, 4>;

#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
constexpr uint64_t kHandleBytes = 0;
#else
constexpr uint64_t kHandleBytes = sizeof(HandleEntry);
#endif
// Demand q22 before restricting growth to the residents' known bits. The
// q21->q22 doubling stays within one 4096-Chunk segment, so the added cost is
// 2048 locks and live handles; widening saves one packed bit per route.
// Derive the population from the actual objects, not the sizing function.
constexpr uint64_t kIncomingBound =
    ((uint64_t{1} << 21) / axiom::kTrlSlotsPerChunk) *
        (sizeof(std::atomic<uint8_t>) + kHandleBytes) * 8u + 1u;

void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

bool Has(Map& map, uint64_t hash, uint16_t value) {
    const auto found = map.GetByHash(hash);
    return std::find(found.begin(), found.end(), value) != found.end();
}

// Readers deliberately overlap publication, parent migration and width refresh.
// Stop/join also runs on a failed assertion, so failure cannot strand a reader.
struct Readers {
    Map& map;
    const Runs& runs;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> checks{0}, misses{0};
    std::thread worker;
    Readers(Map& m, const Runs& r) : map(m), runs(r), worker([this] {
        size_t i = 0;
        while (!stop.load(std::memory_order_acquire)) {
            for (uint16_t v : {uint16_t{0}, uint16_t{1}})
                if (!Has(map, runs[v][i % runs[v].size()], v)) ++misses;
            ++i;
            checks.fetch_add(1, std::memory_order_release);
        }
    }) {
        while (checks.load(std::memory_order_acquire) == 0) std::this_thread::yield();
    }
    void Finish() {
        stop.store(true, std::memory_order_release);
        if (worker.joinable()) worker.join();
    }
    ~Readers() { Finish(); }
};

void CheckPrefixes(Map& map, const Runs& runs, const std::array<uint32_t, 4>& known) {
    for (uint16_t value = 0; value < runs.size(); ++value) {
        if (runs[value].empty()) continue;
        std::unordered_set<uint64_t> prefixes;
        for (uint64_t h : runs[value]) prefixes.insert(h >> (64 - known[value]));
        for (uint64_t h : runs[value]) {
            Require(Has(map, h, value), "missing positive route");
            // Unknown suffix changes MUST still match; do not count padding as
            // precision. Flipping a known bit must obey the exact prefix set.
            for (uint64_t probe : {h ^ (uint64_t{1} << (63 - known[value])),
                                   h ^ (uint64_t{1} << (64 - known[value]))}) {
                Require(Has(map, probe, value) ==
                        (prefixes.count(probe >> (64 - known[value])) != 0),
                        "incorrect known-prefix discrimination");
            }
        }
        auto freeze = map.AcquireSweepWidthFreeze();
        Require(map.CountPackedEntriesForValuesWidthFrozen({value}) == runs[value].size(),
                "route multiplicity changed");
    }
}

void RoundTrip(Map& map, const Runs& runs, const std::array<uint32_t, 4>& known) {
    const auto level = map.GetLevelLayout().front();
    Map restored(std::vector<Map::LevelConfig>{level.cfg});
    for (uint16_t v = 0; v < runs.size(); ++v)
        restored.NotifyBucketCreatedCapped(v, known[v], false);
    for (uint64_t chunk = 0; chunk < level.chunkCount; ++chunk) {
        std::vector<uint8_t> bytes(map.GetSerializedChunkSize(chunk));
        Require(map.SerializeChunk(chunk, bytes.data(), bytes.size()) == bytes.size(),
                "serialize failed");
        Require(restored.DeserializeChunk(chunk, bytes.data(), bytes.size()),
                "restore failed");
    }
    CheckPrefixes(restored, runs, known);
}

void Settle(Map& map, uint32_t level, uint64_t hold) {
    if (hold != 0) Require(map.ReleaseActiveIncomingMigration(level, hold), "release failed");
    map.UnmarkMergeTransition({level}, {level});
    Require(map.SettleReleasedMigrationForSource(level), "migration did not settle");
    const auto memory = map.GetMemoryBreakdown();
    if (!memory.migrating)
        Require(memory.staging_entries == 0 && memory.duplicate_entries == 0,
                "migration retained duplicate routing state");
    Require(memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes,
            "migration exceeded transient budget");
}

void Check(uint32_t quotient, uint32_t field, uint32_t oldest_width,
           uint32_t newer_width, uint32_t target_k, uint32_t expected_quotient,
           bool fresh, bool foreign = false, uint64_t bound = kIncomingBound) {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = quotient;
    cfg.lookaheadBits = field;
    cfg.valueBits = 2;
    cfg.valueMin = 0;
    cfg.valueMax = 3;
    std::vector<Map::LevelConfig> configs{cfg};
    if (foreign) {
        auto other = cfg;
        other.bitSpacePower = 14;
        other.lookaheadBits = quotient + field - 14;
        other.valueBits = 1;
        other.valueMin = 4;
        other.valueMax = 5;
        configs.push_back(other);
    }
    Map map(configs);
    map.SetInsertDeltaCap(0);
    Runs runs;
    std::array<uint32_t, 4> known{quotient + oldest_width, quotient + newer_width,
                                  quotient, target_k};
    std::mt19937_64 rng(0x524541434841424cULL);
    for (uint16_t v : {uint16_t{0}, uint16_t{1}}) {
        runs[v].resize(512);
        for (auto& h : runs[v]) h = rng();
        runs[v][0] = 1;  // A genuine duplicate across runs must retain both routes.
        std::sort(runs[v].begin(), runs[v].end());
        map.NotifyBucketCreatedCapped(v, known[v]);
        map.PutHashBatch(runs[v].data(), runs[v].size(), v, "");
    }
    map.NotifyBucketCreatedCapped(2, quotient);  // Empty ID with zero width is not a constraint.
    map.NotifyBucketCreated(3);
    map.MarkMergeTransition({0}, {0});
    const auto fresh_value = fresh ? std::optional<uint16_t>{3} : std::nullopt;
    uint64_t foreign_hold = 0, foreign_hash = 0;
    if (foreign) {
        foreign_hash = rng();
        map.NotifyBucketCreated(4);
        map.PutHashBatch(&foreign_hash, 1, 4, "");
        map.MarkMergeTransition({1}, {1});
        Require(map.PrepareLevelForActiveIncoming(1, 8192, quotient + field,
                &foreign_hold, 5) == Result::kReady && foreign_hold != 0,
                "could not establish foreign migration");
        Require(map.StagingMigrationOwner(1) == foreign_hold,
                "foreign migration owner is not exact");
    }
    const bool needs_migration = expected_quotient != quotient || target_k > quotient + field;
    if (needs_migration) {
        std::atomic<bool> held{false}, release{false};
        std::thread owner([&] {
            auto freeze = map.AcquireSweepWidthFreeze();
            held.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        });
        while (!held.load(std::memory_order_acquire)) std::this_thread::yield();
        uint64_t refused = 123;
        const auto result = map.PrepareLevelForActiveIncoming(0, bound, target_k,
                                                             &refused, fresh_value);
        release.store(true, std::memory_order_release);
        owner.join();
        Require(result == Result::kDeferred && refused == 0,
                "reachable growth must retry a held sweep, not abort or block");
        Require(map.StagingMigrationOwner(0) == 0 &&
                    (!foreign || map.StagingMigrationOwner(1) == foreign_hold),
                "deferred preparation changed either migration owner");
    }
    {
        Readers readers(map, runs);
        uint64_t hold = 0;
        Require(map.PrepareLevelForActiveIncoming(0, bound, target_k, &hold,
                fresh_value) == Result::kReady, "reachable incoming preparation failed");
        const auto level = map.GetLevelLayout().front();
        Require(level.cfg.bitSpacePower == expected_quotient &&
                level.cfg.bitSpacePower + level.cfg.lookaheadBits == target_k,
                "wrong reachable geometry");
        Require(map.GetValueWidth(0) + expected_quotient == known[0] &&
                map.GetValueWidth(1) + expected_quotient == known[1],
                "padding incorrectly became valid resident precision");
        Require((hold != 0) == needs_migration, "unnecessary or missing migration");
        if (foreign)
            Require(map.StagingMigrationOwner(1) == foreign_hold,
                    "independent reachable growth stole foreign ownership");
        if (fresh) {
            Require(map.GetValueWidth(3) + expected_quotient == target_k,
                    "fresh output did not receive full target precision");
            map.NotifyBucketCreated(3);  // Repeated production allocation notification.
            runs[3].resize(512);
            for (auto& h : runs[3]) h = rng();
            runs[3][0] = 1;
            std::sort(runs[3].begin(), runs[3].end());
            for (size_t i = 0; i < runs[3].size(); i += 64) {
                auto freeze = map.AcquireSweepWidthFreeze();
                map.PutPublishedHashBatchWidthFrozen(runs[3].data() + i, nullptr,
                                                     64, 64, 3, false, nullptr);
            }
        }
        Settle(map, 0, hold);
        readers.Finish();
        Require(readers.misses == 0 && readers.checks != 0, "concurrent reader lost a route");
    }
    if (foreign) {
        Require(map.StagingMigrationOwner(1) == foreign_hold &&
                    Has(map, foreign_hash, 4),
                "independent completion disturbed held foreign routes or ownership");
        Settle(map, 1, foreign_hold);
        Require(Has(map, foreign_hash, 4), "foreign route lost after settlement");
    }
    CheckPrefixes(map, runs, known);
    RoundTrip(map, runs, known);
    std::cout << "reachable incoming PASS q=" << quotient << " field=" << field
              << " resident-widths=" << oldest_width << '/' << newer_width
              << " K=" << target_k << " result-q=" << expected_quotient
              << " fresh=" << fresh << " foreign=" << foreign << '\n';
}

void CheckRefreshEnablesGrowth() {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = 21;
    cfg.lookaheadBits = 1;
    cfg.valueBits = 2;
    cfg.valueMax = 3;
    Map map(std::vector<Map::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    Runs runs;
    std::array<uint32_t, 4> known{21, 22, 21, 24};
    std::mt19937_64 rng(0x52454652455348ULL);
    for (uint16_t v : {uint16_t{0}, uint16_t{1}}) {
        runs[v].resize(2048);
        for (auto& h : runs[v]) h = rng();
        std::sort(runs[v].begin(), runs[v].end());
        map.NotifyBucketCreatedCapped(v, known[v]);
        map.PutHashBatch(runs[v].data(), runs[v].size(), v, "");
    }
    map.NotifyBucketCreatedCapped(2, 21);
    map.MarkMergeTransition({0}, {0});
    uint64_t hold = 0;
    Require(map.PrepareLevelForActiveIncoming(0, kIncomingBound, 23, &hold) == Result::kReady,
            "could not reserve selected-value refresh capacity");
    Settle(map, 0, hold);
    Require(map.GetValueWidth(0) == 0 && map.GetValueWidth(1) == 1,
            "capacity reservation changed actual precision");
    CheckPrefixes(map, runs, known);
    {
        Readers readers(map, runs);
        // Each full-key compaction refreshes only its own old run. The other
        // resident must retain its own precision throughout the first epoch.
        for (uint16_t v : {uint16_t{0}, uint16_t{1}}) {
            Require(map.BeginValueWidthRefresh(v), "could not begin full-key refresh");
            for (size_t i = 0; i < runs[v].size(); i += 64)
                Require(map.RefreshRoutesByHashBatch(runs[v].data() + i, 64, v),
                        "full-key refresh failed");
            map.FinishValueWidthRefresh(v);
            Require(!map.ValueWidthRefreshActive(v), "refresh epoch did not close");
            known[v] = 23;
            if (v == 0) Require(map.GetValueWidth(1) == 1,
                                "unrelated resident was incorrectly regenerated");
        }
        readers.Finish();
        Require(readers.misses == 0, "reader lost a route during regeneration");
    }
    CheckPrefixes(map, runs, known);
    RoundTrip(map, runs, known);
    map.NotifyBucketCreated(3);
    map.MarkMergeTransition({0}, {0});
    hold = 0;
    Require(map.PrepareLevelForActiveIncoming(0, kIncomingBound, 24, &hold, 3) == Result::kReady,
            "repaid resident precision did not permit quotient growth");
    const auto level = map.GetLevelLayout().front();
    Require(level.cfg.bitSpacePower == 22 && level.cfg.lookaheadBits == 2 && hold != 0,
            "quotient failed to grow after real regeneration");
    Require(map.GetValueWidth(0) == 1 && map.GetValueWidth(1) == 1 &&
            map.GetValueWidth(3) == 2, "post-refresh growth corrupted valid widths");
    runs[3].resize(512);
    for (auto& h : runs[3]) h = rng();
    std::sort(runs[3].begin(), runs[3].end());
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(runs[3].data(), nullptr,
            runs[3].size(), runs[3].size(), 3, false, nullptr);
    }
    Settle(map, 0, hold);
    CheckPrefixes(map, runs, known);
    RoundTrip(map, runs, known);
    std::cout << "reachable incoming PASS reserve -> full-key refresh -> quotient growth\n";
}
}  // namespace

int main() {
    try {
        Require(Map::MemoryOptimalBitSpacePower(kIncomingBound, 26) == 22,
                "test population must demand q22 before resident precision caps growth");
        Check(21, 1, 0, 1, 23, 21, true);  // Exact failure: live zero-width resident.
        Check(21, 1, 0, 1, 23, 21, true, true);
        Check(20, 4, 1, 3, 26, 21, true);  // Only part of the ideal jump is reachable.
        Check(20, 4, 2, 4, 26, 22, true);  // Dead width-zero ID must not limit growth.
        Check(21, 4, 0, 1, 25, 21, true);  // Already-reserved field: no migration.
        Check(21, 1, 0, 1, 23, 21, false); // Selected-value fold reserves, not refreshes.
        Check(10, 20, 20, 20, 40, 22, true, false, uint64_t{1} << 30);
        CheckRefreshEnablesGrowth();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "reachable incoming FAIL: " << error.what() << '\n';
        return 1;
    }
}
