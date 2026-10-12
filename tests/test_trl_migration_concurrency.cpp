#include "compaction_route_pipeline.h"
#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {
// No production hooks or extra state: pin physical storage under the existing
// metadata locks, then exercise the real parent and credit ownership paths.
struct TRLMapMigrationConcurrencyTestAccess {
    struct HeldParent {
        TRLMap::LevelState level;
        uint64_t index = UINT64_MAX;
        HeldParent(TRLMap& map, uint32_t li, uint64_t local) {
            auto freeze = map.AcquireSweepWidthFreeze();
            std::lock_guard<std::mutex> writer(map.widen_mutex_);
            level = map.layout_->levels.at(li);
            index = level.baseChunk + local;
            TRLMap::LockLevelChunk(level, index);
        }
        HeldParent(const HeldParent&) = delete;
        ~HeldParent() { Release(); }
        void Release() {
            if (index == UINT64_MAX) return;
            TRLMap::UnlockLevelChunk(level, index);
            index = UINT64_MAX;
        }
    };
    struct Credit {
        TRLMap* map;
        TRLMap::MigrationState* migration;
        uint64_t bytes;
        Credit(TRLMap& owner, TRLMap::MigrationState& state, uint64_t charge)
            : map(&owner), migration(&state), bytes(charge) {}
        Credit(const Credit&) = delete;
        ~Credit() { Release(); }
        void Release() {
            if (bytes == 0) return;
            map->ReleaseMigrationTransient(*migration, bytes);
            bytes = 0;
        }
    };
    static Credit Reserve(TRLMap& map, uint32_t li, uint64_t bytes) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        auto* migration = map.layout_->levels.at(li).migration;
        if (!migration || !map.TryReserveMigrationTransient(*migration, bytes))
            throw std::runtime_error("fixture could not reserve migration credit");
        return Credit(map, *migration, bytes);
    }
    static bool Try(TRLMap& map, uint32_t li, uint64_t bytes) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        auto* migration = map.layout_->levels.at(li).migration;
        if (!migration) throw std::runtime_error("fixture has no migration");
        if (!map.TryReserveMigrationTransient(*migration, bytes)) return false;
        map.ReleaseMigrationTransient(*migration, bytes);
        return true;
    }
    static uint64_t Limit(const TRLMap& map) {
        return map.migration_credit_limit_.load(std::memory_order_acquire);
    }
    static uint64_t Live(const TRLMap& map) {
        return map.migration_credit_live_.load(std::memory_order_acquire);
    }
    static uint32_t Waiters(const TRLMap& map) {
        return map.migration_credit_waiters_.load(std::memory_order_acquire);
    }
    static auto HoldWaitMutex(TRLMap& map) {
        return std::unique_lock<std::mutex>(map.migration_credit_wait_mutex_);
    }
    struct State {
        uint64_t limit, local_live, old_parents, flips, next_parent;
        bool old_authority;
    };
    static State Inspect(TRLMap& map, uint32_t li, uint64_t local = 0) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto* migration = map.layout_->levels.at(li).migration;
        if (!migration) return {};
        return {migration->transient_credit_limit,
                migration->transient_credit_live.load(std::memory_order_acquire),
                migration->old_num_chunks,
                migration->flips.load(std::memory_order_acquire),
                migration->background_next_parent,
                local < migration->old_num_chunks &&
                    migration->old_chunk_valid[local].load(std::memory_order_acquire) != 0};
    }
    static bool Migrate(TRLMap& map, uint32_t li, uint64_t local) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& layout = *map.layout_;
        return map.MigrateLazyWidenParentWidthFrozen(
            layout, li, layout.levels.at(li).baseChunk + local, true);
    }
    static bool Drain(TRLMap& map) { return map.DrainLazyWidenMigration(); }
    static bool BeginLazy(TRLMap& map, uint32_t li) {
        return map.WidenLevelBitspace(li, false, true);
    }
    static uint64_t WaveParents(const axiom::CompactionRoutePipeline& pipeline) {
        return pipeline.worker_count() * TRLMap::kChunksPerSeg;
    }
};
}

namespace {
thread_local bool fail_next_entries = false;
}
extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" uint64_t __wrap_rinne_halloc(size_t bytes) {
    if (fail_next_entries) {
        fail_next_entries = false;
        return 0;
    }
    return __real_rinne_halloc(bytes);
}

namespace {
using Map = axiom::TRLMap;
using Access = axiom::TRLMapMigrationConcurrencyTestAccess;
using Result = Map::RegenerationCapacityResult;
using namespace std::chrono_literals;

void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template<class Predicate> bool Until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    return predicate();
}
bool Has(Map& map, uint64_t hash, uint16_t value) {
    const auto found = map.GetByHash(hash);
    return std::find(found.begin(), found.end(), value) != found.end();
}
Map::LevelConfig Level(uint32_t bsp, uint32_t k, uint16_t value) {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = bsp;
    cfg.lookaheadBits = k - bsp;
    cfg.valueBits = 1;
    cfg.valueMin = value;
    cfg.valueMax = value + 1;
    return cfg;
}
struct Fixture {
    static constexpr uint32_t target = 37;
    static constexpr size_t count = 2048;
    const uint32_t fit = Map::MemoryOptimalBitSpacePower(2 * count, target);
    Map map;
    std::vector<uint64_t> resident[2];
    uint64_t hold[2] = {};
    Fixture() : map(std::vector<Map::LevelConfig>{
        Level(fit - 1, target, 0), Level(fit - 1, target, 2)}) {
        map.SetInsertDeltaCap(0);
        std::mt19937_64 rng(0x494e444550454e44ULL);
        for (uint32_t li = 0; li < 2; ++li) {
            resident[li].resize(count);
            for (auto& hash : resident[li]) hash = rng();
            resident[li][0] = 1; // Parent zero is genuinely populated.
            std::sort(resident[li].begin(), resident[li].end());
            map.NotifyBucketCreated(2 * li);
            map.PutHashBatch(resident[li].data(), count, 2 * li, "");
        }
    }
    void Begin(uint32_t li) {
        map.MarkMergeTransition({li}, {li});
        map.NotifyBucketCreated(2 * li + 1);
        Require(map.PrepareLevelForActiveIncoming(li, 2 * count, target,
                    &hold[li], 2 * li + 1) == Result::kReady && hold[li] != 0,
                "fixture did not publish an owned migration");
    }
    void Release(uint32_t li) {
        Require(map.ReleaseActiveIncomingMigration(li, hold[li]), "owner release failed");
        map.UnmarkMergeTransition({li}, {li});
    }
    void Finish(uint32_t li) {
        Release(li);
        Require(map.SettleReleasedMigrationForSource(li), "migration did not settle");
    }
    void Routes() {
        for (uint32_t li = 0; li < 2; ++li)
            for (uint64_t hash : resident[li])
                Require(Has(map, hash, 2 * li), "migration lost a resident route");
    }
    void Settled() {
        const auto memory = map.GetMemoryBreakdown();
        Require(!memory.migrating && memory.staging_entries == 0 &&
                    memory.duplicate_entries == 0 && Access::Live(map) == 0 &&
                    Access::Limit(map) == 0 &&
                    memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes,
                "settled migrations retained credit, duplicate state, or excess memory");
        Routes();
    }
};

void CommonCapAndUncontendedPath() {
    Fixture f;
    f.Begin(1);
    const uint64_t deep_limit = Access::Inspect(f.map, 1).limit;
    f.Begin(0);
    const uint64_t shallow_limit = Access::Inspect(f.map, 0).limit;
    Require(deep_limit != 0 && shallow_limit != 0 &&
                Access::Limit(f.map) == std::max(deep_limit, shallow_limit),
            "concurrent levels multiplied the existing transient allowance");
    {
        auto full = Access::Reserve(f.map, 1, Access::Limit(f.map));
        Require(!Access::Try(f.map, 0, 1) &&
                    Access::Live(f.map) == Access::Limit(f.map) &&
                    Access::Inspect(f.map, 0).local_live == 0,
                "independent levels overcommitted the common cap");
    }
    Require(Access::Live(f.map) == 0, "credit reservation leaked");
    // An uncontended reserve/release must finish while the sleeping-path
    // mutex is physically held. This detects a replacement global gate.
    std::future<bool> reserve;
    auto wait_mutex = Access::HoldWaitMutex(f.map);
    reserve = std::async(std::launch::async, [&] { return Access::Try(f.map, 0, 1); });
    Require(reserve.wait_for(5s) == std::future_status::ready && reserve.get(),
            "uncontended accounting serialized through the wait mutex");
    wait_mutex.unlock();
    f.Finish(0);
    f.Finish(1);
    f.Settled();
}

void AllocationFailureCleanup() {
#ifndef AXIOM_TRLMAP_MALLOC_ENTRIES
    Fixture f;
    f.Begin(1);
    f.Begin(0);
    const auto before = Access::Inspect(f.map, 0);
    fail_next_entries = true;
    bool failed = false;
    try { Access::Migrate(f.map, 0, 0); }
    catch (const std::bad_alloc&) { failed = true; }
    Require(failed && !fail_next_entries && Access::Live(f.map) == 0 &&
                Access::Inspect(f.map, 0).local_live == 0 &&
                Access::Inspect(f.map, 0).old_authority &&
                Access::Inspect(f.map, 0).flips == before.flips &&
                f.map.StagingMigrationOwner(1) == f.hold[1],
            "failed parent copy leaked credit or changed authoritative ownership");
    f.Routes();
    Require(Access::Migrate(f.map, 0, 0), "failed allocation could not retry");
    f.Finish(0);
    f.Finish(1);
    f.Settled();
#endif
}

void SaturatedDemandUnlocksParent() {
    Fixture f;
    f.Begin(1);
    f.Begin(0);
    std::future<void> demand;
    std::future<bool> reader;
    // This guard dies before async futures join on ANY failed assertion.
    auto full = Access::Reserve(f.map, 1, Access::Limit(f.map));
    const uint64_t incoming = 7; // The populated old parent zero.
    demand = std::async(std::launch::async, [&] {
        auto freeze = f.map.AcquireSweepWidthFreeze();
        f.map.PutPublishedHashBatchWidthFrozen(&incoming, nullptr, 1, 1, 1, false, nullptr);
    });
    Require(Until([&] { return Access::Waiters(f.map) != 0; }),
            "demand did not reach the saturated-credit wait boundary");
    reader = std::async(std::launch::async, [&] { return Has(f.map, 1, 0); });
    Require(reader.wait_for(5s) == std::future_status::ready && reader.get(),
            "saturated demand retained its physical parent lock");
    Require(demand.wait_for(0ms) == std::future_status::timeout &&
                Access::Inspect(f.map, 0).old_authority &&
                Access::Inspect(f.map, 0).local_live == 0,
            "saturated demand overcommitted or prematurely published its parent");
    full.Release();
    Require(demand.wait_for(5s) == std::future_status::ready,
            "released credit did not wake saturated demand");
    demand.get();
    Require(Access::Waiters(f.map) == 0 && Access::Live(f.map) == 0 &&
                Has(f.map, incoming, 1),
            "demand retry leaked credit or lost its incoming route");
    f.Finish(0);
    f.Finish(1);
    f.Settled();
}

void BackgroundSkipsBlockedParent(bool saturated) {
    Fixture f;
    f.Begin(1);
    f.Release(1);
    std::future<bool> drain;
    // Hold exactly the real dependency, without retaining width_freeze or
    // widen_mutex. A background attempt must skip it and relinquish admission.
    if (saturated) {
        auto full = Access::Reserve(f.map, 1, Access::Limit(f.map));
        drain = std::async(std::launch::async, [&] { return Access::Drain(f.map); });
        Require(drain.wait_for(5s) == std::future_status::ready && drain.get(),
                "background drain waited on saturated credit");
        Require(Access::Waiters(f.map) == 0 && Access::Inspect(f.map, 1).old_authority,
                "background saturation became a demand wait or changed authority");
        f.Begin(0);
        Require(f.map.StagingMigrationOwner(1) == f.hold[1],
                "independent publication displaced the credit-held migration");
    } else {
        Access::HeldParent held(f.map, 1, 0);
        drain = std::async(std::launch::async, [&] { return Access::Drain(f.map); });
        Require(drain.wait_for(5s) == std::future_status::ready && drain.get(),
                "background drain waited on a physically held parent");
        Require(Access::Inspect(f.map, 1).old_authority,
                "background drain bypassed physical parent ownership");
        f.Begin(0);
        Require(f.map.StagingMigrationOwner(1) == f.hold[1],
                "shallow publication failed while the deep parent remained held");
    }
    f.Finish(0);
    Require(f.map.SettleReleasedMigrationForSource(1), "released background owner did not settle");
    f.Settled();
}

void BoundedBackgroundWave() {
    constexpr uint32_t target = 37;
    const uint32_t fit = Map::MemoryOptimalBitSpacePower(4096, target);
    Map map(std::vector<Map::LevelConfig>{Level(fit - 1, target, 0), Level(24, target, 2)});
    map.SetInsertDeltaCap(0);
    uint64_t shallow[] = {1, UINT64_MAX};
    uint64_t deep[] = {1, UINT64_C(1) << 63, UINT64_MAX};
    map.NotifyBucketCreated(0);
    map.PutHashBatch(shallow, 2, 0, "");
    map.NotifyBucketCreated(2);
    map.PutHashBatch(deep, 3, 2, "");
    Require(Access::BeginLazy(map, 1), "large deep level did not publish lazy widen");
    axiom::CompactionRoutePipeline pipeline(2);
    map.SetMigrationRoutePipeline(&pipeline);
    struct Detach {
        Map& map;
        ~Detach() { map.SetMigrationRoutePipeline(nullptr); }
    } detach{map};
    const auto before = Access::Inspect(map, 1);
    Require(before.old_parents > Access::WaveParents(pipeline),
            "fixture does not span multiple topology-derived waves");
    Require(Access::Drain(map), "background wave did not execute");
    const auto after = Access::Inspect(map, 1);
    Require(after.old_parents == before.old_parents && after.flips > before.flips &&
                after.flips - before.flips <= Access::WaveParents(pipeline) &&
                after.flips < after.old_parents && after.next_parent != 0,
            "one drain call copied the entire level instead of one bounded wave");
    map.MarkMergeTransition({0}, {0});
    map.NotifyBucketCreated(1);
    uint64_t hold = 0;
    Require(map.PrepareLevelForActiveIncoming(0, 4096, target, &hold, 1) ==
                Result::kReady && hold != 0 && Access::Inspect(map, 1).old_parents != 0,
            "independent geometry did not publish between deep background waves");
    Require(map.ReleaseActiveIncomingMigration(0, hold), "shallow wave owner release failed");
    map.UnmarkMergeTransition({0}, {0});
    Require(map.SettleReleasedMigrationForSource(0) &&
                map.SettleReleasedMigrationForSource(1),
            "bounded background waves did not eventually settle");
    for (auto hash : shallow) Require(Has(map, hash, 0), "shallow wave route lost");
    for (auto hash : deep) Require(Has(map, hash, 2), "deep wave route lost");
    const auto memory = map.GetMemoryBreakdown();
    Require(!memory.migrating && memory.staging_entries == 0 && Access::Live(map) == 0 &&
                memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes,
            "background wave completion retained staging memory or exceeded cap");
}
}

int main() {
    try {
        CommonCapAndUncontendedPath();
        AllocationFailureCleanup();
        SaturatedDemandUnlocksParent();
        BackgroundSkipsBlockedParent(false);
        BackgroundSkipsBlockedParent(true);
        BoundedBackgroundWave();
        std::cout << "migration concurrency: common cap, atomic fast path, failed allocation, "
                     "unlocked demand retry, skipped background dependencies and bounded waves OK\n";
    } catch (const std::exception& error) {
        std::cerr << "migration concurrency: " << error.what() << '\n';
        return 1;
    }
}
