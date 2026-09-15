#include "trl_map.h"
#include "compaction_route_pipeline.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace {
bool Has(const std::vector<uint16_t>& values, uint16_t value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}
}  // namespace

int main() {
    axiom::TRLMap map(uint64_t{1} << 14, 20, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreated(0);
    map.NotifyBucketCreated(1);
    std::mt19937_64 rng(0x70726570617265ULL);
    std::vector<uint64_t> resident(10000), incoming(10000);
    for (auto& hash : resident) hash = rng();
    for (auto& hash : incoming) hash = rng();
    resident[0] = 1;  // the rejected-admission parent is definitely populated
    map.PutHashBatch(resident.data(), resident.size(), 0, std::string());
    map.MarkMergeTransition({0}, {0});
    uint64_t hold = 0;
    if (map.PrepareLevelForActiveIncoming(
            0, resident.size() + incoming.size(), 34, &hold) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady || hold == 0)
        return 1;
    const auto plan = map.PlanActiveIncomingPreparation(1);
    if (plan.ownership_epoch != hold || plan.level_idx != 0 ||
        plan.parent_count < 2) return 1;
    uint64_t rejected = 0, released = 0;
    if (map.TryPrepareActiveIncomingParent(plan, 0,
            [&](uint64_t) { ++rejected; return false; },
            [&](uint64_t) { ++released; }) || rejected != 1 || released != 0 ||
        map.GetMemoryBreakdown().staging_entries != 0) return 1;
    auto stale = plan;
    ++stale.ownership_epoch;
    if (map.TryPrepareActiveIncomingParent(stale, 0,
            [&](uint64_t) { ++rejected; return false; },
            [&](uint64_t) { ++released; }) || rejected != 1) return 1;

    // Journal buffers already occupy most of the same gate. Parallel
    // preparation may use only the remainder, with exact ledger release.
    axiom::CompactionRoutePipeline ledger(1);
    constexpr uint64_t kLimit = 256u << 10;
    constexpr uint64_t kProducer = 192u << 10;
    ledger.AccountRouteMemory(kProducer, 0, 0);
    std::mutex memory_mutex;
    uint64_t live = kProducer, peak = live;
    auto reserve = [&](uint64_t bytes) {
        std::lock_guard<std::mutex> lock(memory_mutex);
        if (bytes > kLimit - live) return false;
        live += bytes;
        peak = std::max(peak, live);
        ledger.AccountRouteMemory(0, 0, bytes);
        return true;
    };
    auto release = [&](uint64_t bytes) {
        std::lock_guard<std::mutex> lock(memory_mutex);
        if (bytes > live - kProducer) std::abort();
        live -= bytes;
        ledger.ReleaseRouteMemory(0, 0, bytes);
    };
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> misses{0}, next{0}, prepared{0};
    std::thread reader([&] {
        size_t i = 0;
        while (!stop.load(std::memory_order_acquire)) {
            if (!Has(map.GetByHash(resident[i++ % resident.size()]), 0))
                misses.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::vector<std::thread> workers;
    for (unsigned worker = 0; worker < 8; ++worker) workers.emplace_back([&] {
        for (;;) {
            const uint64_t ordinal = next.fetch_add(1);
            if (ordinal >= plan.parent_count) return;
            if (map.TryPrepareActiveIncomingParent(plan, ordinal, reserve, release))
                prepared.fetch_add(1);
        }
    });
    for (auto& worker : workers) worker.join();
    stop.store(true, std::memory_order_release);
    reader.join();
    const auto memory = ledger.GetRouteMemoryStats();
    if (misses != 0 || prepared == 0 || live != kProducer || peak > kLimit ||
        memory.gate_reserved_peak_bytes > kLimit ||
        memory.map_transient_reserved_live_bytes != 0 ||
        map.GetLevelPackedEntryCount(0) != resident.size()) return 1;

    // Preparation preserves old witnesses and cannot create output witnesses.
    for (uint64_t hash : resident)
        if (!Has(map.GetByHash(hash), 0) || Has(map.GetByHash(hash), 1)) return 1;
    std::sort(incoming.begin(), incoming.end());
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(incoming.data(), nullptr,
            incoming.size(), incoming.size(), 1, false, nullptr);
    }
    if (!map.ReleaseActiveIncomingMigration(0, hold)) return 1;
    if (map.TryPrepareActiveIncomingParent(plan, 0,
            [&](uint64_t) { ++rejected; return false; },
            [&](uint64_t) { ++released; }) || rejected != 1) return 1;
    map.UnmarkMergeTransition({0}, {0});
    if (!map.SettleReleasedMigrationForSource(0)) return 1;
    for (uint64_t hash : resident)
        if (!Has(map.GetByHash(hash), 0)) return 1;
    for (uint64_t hash : incoming)
        if (!Has(map.GetByHash(hash), 1)) return 1;
    ledger.ReleaseRouteMemory(kProducer, 0, 0);
    if (ledger.GetRouteMemoryStats().gate_reserved_live_bytes != 0) return 1;
    std::cout << "producer preparation: visibility, rejection, stale epoch, "
              << "shared memory gate and consumer fallback passed; prepared="
              << prepared << " peak=" << peak << '/' << kLimit << '\n';
}
