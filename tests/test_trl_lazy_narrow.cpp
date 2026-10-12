#include "trl_map.h"
#include "compaction_route_pipeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {
struct TRLMapNarrowMigrationTestAccess {
    struct HeldParent {
        TRLMap::LevelState level;
        uint64_t chunk;
        HeldParent(TRLMap& map, uint64_t local) {
            auto freeze = map.AcquireSweepWidthFreeze();
            std::lock_guard<std::mutex> writer(map.widen_mutex_);
            level = map.layout_->levels.at(0);
            chunk = level.baseChunk + local;
            TRLMap::LockLevelChunk(level, chunk);
        }
        ~HeldParent() { if (chunk != UINT64_MAX) Release(); }
        void Release() {
            TRLMap::UnlockLevelChunk(level, chunk);
            chunk = UINT64_MAX;
        }
    };
    static void Narrow(TRLMap& map) { map.NarrowLevelBitspace(0); }
    static bool Drain(TRLMap& map) { return map.SettleReleasedMigrationForSource(0); }
    static bool Migrate(TRLMap& map, uint64_t local) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& lay = *map.layout_;
        return map.MigrateLazyWidenParentWidthFrozen(
            lay, 0, lay.levels[0].baseChunk + local, true);
    }
    static std::vector<uint8_t> Authority(TRLMap& map) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto* mig = map.layout_->levels.at(0).migration;
        if (mig == nullptr) return {};
        std::vector<uint8_t> result(mig->old_num_chunks);
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = mig->old_chunk_valid[i].load(std::memory_order_acquire);
        return result;
    }
    static uint64_t LiveCredit(TRLMap& map) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        auto* mig = map.layout_->levels.at(0).migration;
        if (mig == nullptr) return 0;
        return mig->transient_credit_live.load(std::memory_order_acquire);
    }
};
} // namespace axiom

namespace {
thread_local bool fail_next_entries = false;
std::atomic<bool> fail_next_worker_entries{false};
}
extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" uint64_t __wrap_rinne_halloc(size_t bytes) {
    if (fail_next_entries ||
        fail_next_worker_entries.exchange(false, std::memory_order_relaxed)) {
        fail_next_entries = false;
        return 0;
    }
    return __real_rinne_halloc(bytes);
}

namespace {
using Access = axiom::TRLMapNarrowMigrationTestAccess;
using namespace std::chrono_literals;

bool Has(axiom::TRLMap& map, uint64_t hash, uint16_t value) {
    const auto values = map.GetByHash(hash);
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool IndependentProgress() {
    axiom::TRLMap map(uint64_t{1} << 14, 12, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    uint64_t resident[] = {0, UINT64_C(1) << 60, UINT64_MAX};
    map.PutHashBatch(resident, 3, 0, std::string());
    Access::HeldParent held(map, 0);
    auto narrow = std::async(std::launch::async, [&] { Access::Narrow(map); });
    const bool metadata_published =
        narrow.wait_for(250ms) == std::future_status::ready;
    std::promise<void> entered;
    auto pair_write = std::async(std::launch::async, [&] {
        entered.set_value();
        uint64_t hash = 7;
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(&hash, nullptr, 1, 1, 1,
                                            false, nullptr);
    });
    entered.get_future().wait();
    const bool pair_waited = pair_write.wait_for(50ms) !=
                             std::future_status::ready;
    auto unrelated = std::async(std::launch::async, [&] {
        uint64_t hash = UINT64_MAX - 7;
        map.PutHashBatch(&hash, 1, 2, std::string());
        return Has(map, hash, 2);
    });
    const bool route_progress =
        unrelated.wait_for(250ms) == std::future_status::ready;
    held.Release();
    narrow.get();
    pair_write.get();
    const bool bytes_ok = unrelated.get() && Has(map, 7, 1);
    if (!metadata_published || !pair_waited || !route_progress || !bytes_ok) {
        std::cerr << "narrowing blocked unrelated routing: publication="
                  << metadata_published << " pair_waited=" << pair_waited
                  << " unrelated=" << route_progress << '\n';
        return false;
    }
    if (!map.GetMemoryBreakdown().migrating || !Access::Drain(map) ||
        map.GetMemoryBreakdown().migrating) return false;
    for (auto hash : resident) if (!Has(map, hash, 0)) return false;
    return true;
}

bool PairVisibilityAndDrain() {
    axiom::TRLMap map(uint64_t{1} << 14, 10, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(0, 14 + 5);
    std::mt19937_64 rng(91);
    std::vector<uint64_t> hashes(4096);
    for (auto& hash : hashes) hash = rng();
    std::sort(hashes.begin(), hashes.end());
    map.PutHashBatch(hashes.data(), hashes.size(), 0, std::string());
    map.PutHashBatch(hashes.data(), hashes.size(), 1, std::string());
    const auto count_before = map.GetLevelPackedEntryCount(0);
    Access::Narrow(map);
    const auto mixed = map.GetLevelLayout();
    if (!map.GetMemoryBreakdown().migrating ||
        mixed[0].cfg.bitSpacePower != 13 ||
        mixed[0].cfg.lookaheadBits != 11 || map.GetValueWidth(0) != 6)
        return false;
    // Demand through the odd sibling must atomically retire the entire pair.
    if (!Access::Migrate(map, 1)) return false;
    const auto authority = Access::Authority(map);
    if (authority.size() != 16 || authority[0] != 0 || authority[1] != 0 ||
        std::count(authority.begin(), authority.end(), uint8_t{0}) != 2)
        return false;
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.MinChunkPrefixBitsWidthFrozen({0}, true) != 3 ||
            map.CountPackedEntriesForValuesWidthFrozen({0, 1}) != count_before)
            return false;
    }
    if (map.MinLiveKnownBits(0) != 19) return false;
    for (auto hash : hashes)
        if (!Has(map, hash, 0) || !Has(map, hash, 1)) return false;
    const std::vector<uint64_t> removed(hashes.begin(), hashes.begin() + 100);
    map.RemoveRoutesByHashBatch(removed.data(), removed.size(), {0});
    uint64_t newcomer = rng();
    map.PutHashBatch(&newcomer, 1, 2, std::string());
    axiom::TRLMap::LevelConfig appended;
    appended.bitSpacePower = 10;
    appended.lookaheadBits = 10;
    appended.valueBits = 2;
    appended.valueMin = 16;
    appended.valueMax = 19;
    if (!map.AddLevel(appended) || !map.ResizeEmptyLevel(1, 11, 9))
        return false;
    map.PutHashBatch(&newcomer, 1, 19, std::string());
    axiom::CompactionRoutePipeline pipeline(4);
    map.SetMigrationRoutePipeline(&pipeline);
    const auto before = pipeline.GetStats();
    if (!Access::Drain(map)) return false;
    const auto after = pipeline.GetStats();
    map.SetMigrationRoutePipeline(nullptr);
    const auto memory = map.GetMemoryBreakdown();
    if (memory.migrating ||
        after.submitted == before.submitted ||
        after.completed - before.completed != after.submitted - before.submitted ||
        memory.lazy_widen_drain_peak_bytes > memory.lazy_widen_drain_limit_bytes ||
        map.GetLevelPackedEntryCount(0) != count_before - removed.size() + 1 ||
        map.GetLevelLayout()[1].cfg.bitSpacePower != 11 ||
        !Has(map, newcomer, 2) || !Has(map, newcomer, 19)) return false;
    for (size_t i = 0; i < hashes.size(); ++i) {
        if (!Has(map, hashes[i], 1) ||
            (i >= removed.size() && !Has(map, hashes[i], 0))) return false;
    }
    // Another episode may start only after promotion, preserving K again.
    Access::Narrow(map);
    if (!Access::Drain(map) || map.GetMemoryBreakdown().migrating ||
        map.GetLevelLayout()[0].cfg.bitSpacePower != 12 ||
        map.GetValueWidth(0) != 7) return false;
    for (size_t i = removed.size(); i < hashes.size(); ++i)
        if (!Has(map, hashes[i], 0)) return false;
    return true;
}

bool AllocationRetry() {
#ifndef AXIOM_TRLMAP_MALLOC_ENTRIES
    axiom::TRLMap map(uint64_t{1} << 14, 10, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    uint64_t hashes[] = {0, UINT64_C(1) << 60};
    map.PutHashBatch(hashes, 2, 0, std::string());
    Access::Narrow(map);
    fail_next_entries = true;
    bool failed = false;
    try { Access::Migrate(map, 1); }
    catch (const std::bad_alloc&) { failed = true; }
    const auto authority = Access::Authority(map);
    if (!failed || fail_next_entries || Access::LiveCredit(map) != 0 ||
        std::count(authority.begin(), authority.end(), uint8_t{0}) != 0 ||
        !Has(map, hashes[0], 0) || !Has(map, hashes[1], 0) ||
        !Access::Migrate(map, 1) || !Access::Drain(map)) return false;
    for (auto hash : hashes) if (!Has(map, hash, 0)) return false;
#endif
    return true;
}

bool BackgroundAllocationRetry() {
#ifndef AXIOM_TRLMAP_MALLOC_ENTRIES
    axiom::TRLMap map(uint64_t{1} << 18, 20, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    std::mt19937_64 rng(195);
    std::vector<uint64_t> hashes(20000);
    for (auto& hash : hashes) hash = rng();
    std::sort(hashes.begin(), hashes.end());
    map.PutHashBatch(hashes.data(), hashes.size(), 0, std::string());
    Access::Narrow(map);
    axiom::CompactionRoutePipeline pipeline(4);
    map.SetMigrationRoutePipeline(&pipeline);
    fail_next_worker_entries.store(true, std::memory_order_relaxed);
    map.StartLevelLoadWorkers(0.0, 1ms);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (map.GetMemoryBreakdown().migrating &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    map.StopLevelLoadWorkers();
    map.SetMigrationRoutePipeline(nullptr);
    const auto memory = map.GetMemoryBreakdown();
    if (fail_next_worker_entries.exchange(false) || memory.migrating ||
        Access::LiveCredit(map) != 0 ||
        memory.lazy_widen_drain_peak_bytes == 0 ||
        memory.lazy_widen_drain_peak_bytes > memory.lazy_widen_drain_limit_bytes)
        return false;
    for (auto hash : hashes) if (!Has(map, hash, 0)) return false;
#endif
    return true;
}

bool ConcurrentReadersAndRoutes() {
    axiom::TRLMap map(uint64_t{1} << 18, 20, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    std::mt19937_64 rng(194);
    std::vector<uint64_t> resident(20000), incoming(2000);
    for (auto& hash : resident) hash = rng();
    for (auto& hash : incoming) hash = rng();
    std::sort(resident.begin(), resident.end());
    std::sort(incoming.begin(), incoming.end());
    map.PutHashBatch(resident.data(), resident.size(), 0, std::string());
    map.PutHashBatch(resident.data(), resident.size(), 1, std::string());
    Access::Narrow(map);
    axiom::CompactionRoutePipeline pipeline(4);
    map.SetMigrationRoutePipeline(&pipeline);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> checks{0}, misses{0};
    std::thread reader([&] {
        size_t i = 0;
        while (!stop.load(std::memory_order_acquire)) {
            if (!Has(map, resident[i++ % resident.size()], 0)) ++misses;
            ++checks;
        }
    });
    while (checks.load() < 100) std::this_thread::yield();
    auto inserts = std::async(std::launch::async, [&] {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(incoming.data(), nullptr,
            incoming.size(), incoming.size(), 2, false, nullptr);
    });
    auto removes = std::async(std::launch::async, [&] {
        map.RemoveRoutesByHashBatch(resident.data(), resident.size(), {1});
    });
    const bool drained = Access::Drain(map);
    inserts.get();
    removes.get();
    stop.store(true, std::memory_order_release);
    reader.join();
    map.SetMigrationRoutePipeline(nullptr);
    if (!drained || misses.load() != 0 || checks.load() < 100 ||
        map.GetMemoryBreakdown().migrating) return false;
    for (auto hash : resident) if (!Has(map, hash, 0)) return false;
    for (auto hash : incoming) if (!Has(map, hash, 2)) return false;
    const auto memory = map.GetMemoryBreakdown();
    return memory.lazy_widen_drain_peak_bytes != 0 &&
        memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes;
}
} // namespace

int main() {
    if (!IndependentProgress()) return 1;
    if (!PairVisibilityAndDrain()) {
        std::cerr << "narrow pair visibility/drain failed\n";
        return 1;
    }
    if (!AllocationRetry() || !BackgroundAllocationRetry() ||
        !ConcurrentReadersAndRoutes()) {
        std::cerr << "narrow retry/concurrent route model failed\n";
        return 1;
    }
    std::cout << "Lazy narrow progress, pair visibility and drain passed\n";
}
