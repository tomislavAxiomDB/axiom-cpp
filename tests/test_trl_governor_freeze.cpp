#include "trl_map.h"
#include "compaction_route_pipeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

bool HasValue(const std::vector<uint16_t>& candidates, uint16_t value) {
    return std::find(candidates.begin(), candidates.end(), value) !=
           candidates.end();
}

}  // namespace

int main() {
    using namespace std::chrono_literals;

    axiom::TRLMap map(uint64_t{1} << 10, 8, 4, 1, "", false);
    map.SetInsertDeltaCap(0);

    std::vector<uint64_t> hashes;
    hashes.reserve(256);
    for (uint64_t i = 0; i < 256; ++i)
        hashes.push_back(i * UINT64_C(0x9e3779b97f4a7c15));
    std::sort(hashes.begin(), hashes.end());
    map.PutHashBatch(hashes.data(), hashes.size(), 0, std::string());

    const auto before = map.GetLevelLayout();
    if (before.size() != 1) return 1;

    // Configure the governor while pinning the initial layout long enough to
    // derive the target exercised by both deferral paths below.
    auto sizing_sweep = map.AcquireSweepWidthFreeze();
    map.StartLevelLoadWorkers(0.0, 1ms, 0.0, 0.785, 0.05);
    const uint32_t target_k = map.ContractKeffForLevel(
        0, hashes.size(), {}, false);
    const uint32_t target_bsp = axiom::TRLMap::MemoryOptimalBitSpacePower(
        hashes.size(), target_k);
    const uint32_t target_la = std::clamp<uint32_t>(
        target_k > target_bsp
            ? target_k - target_bsp
            : 1u,
        1u, std::min<uint32_t>(56u, 64u - target_bsp));
    map.StopLevelLoadWorkers();
    sizing_sweep.unlock();
    if (target_bsp == before[0].cfg.bitSpacePower &&
        target_la == before[0].cfg.lookaheadBits) {
        std::cerr << "governor freeze test did not create a geometry target\n";
        return 1;
    }

    // The freeze is map-wide, so a transition on an entirely different level
    // must defer this level's background geometry too. With only the old
    // per-level mask test, level 0 would migrate while the unrelated bit was
    // set and then block that transition's next wave of route sweeps.
    map.MarkMergeTransition({}, {1});
    map.StartLevelLoadWorkers(0.0, 1ms, 0.0, 0.785, 0.05);
    const auto transition_deadline = std::chrono::steady_clock::now() + 2s;
    while (map.GovernorTransitionDeferrals() == 0 &&
           std::chrono::steady_clock::now() < transition_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    const auto during_transition = map.GetLevelLayout();
    const bool transition_migrated = during_transition.size() != 1 ||
        during_transition[0].cfg.bitSpacePower != before[0].cfg.bitSpacePower ||
        during_transition[0].cfg.lookaheadBits != before[0].cfg.lookaheadBits;
    if (map.GovernorTransitionDeferrals() == 0 || transition_migrated ||
        map.GovernorSettled()) {
        map.StopLevelLoadWorkers();
        map.UnmarkMergeTransition({}, {1});
        std::cerr << "governor geometry ran through an active transition\n";
        return 1;
    }
    auto transition_sweep = std::async(std::launch::async, [&map]() {
        auto guard = map.AcquireSweepWidthFreeze();
        return guard.owns_lock();
    });
    if (transition_sweep.wait_for(250ms) != std::future_status::ready ||
        !transition_sweep.get()) {
        map.StopLevelLoadWorkers();
        map.UnmarkMergeTransition({}, {1});
        std::cerr << "deferred transition still blocked a route sweep\n";
        return 1;
    }
    map.StopLevelLoadWorkers();
    map.UnmarkMergeTransition({}, {1});

    // Independently cover the race where a sweep starts without a transition
    // mask. Governor rela must try-lock and retry rather than queue a writer.
    auto sweep = map.AcquireSweepWidthFreeze();
    map.StartLevelLoadWorkers(0.0, 1ms, 0.0, 0.785, 0.05);
    const auto deferral_deadline = std::chrono::steady_clock::now() + 2s;
    while (map.GovernorRelaDeferrals() == 0 &&
           std::chrono::steady_clock::now() < deferral_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    if (map.GovernorRelaDeferrals() == 0) {
        sweep.unlock();
        map.StopLevelLoadWorkers();
        std::cerr << "governor never attempted a deferred rela\n";
        return 1;
    }

    // A later route task must still acquire the shared freeze immediately.
    // Under the old blocking governor rela, writer preference held this task
    // behind the queued governor until the first sweep released its lock.
    auto later_sweep = std::async(std::launch::async, [&map]() {
        auto guard = map.AcquireSweepWidthFreeze();
        return guard.owns_lock();
    });
    const bool route_convoy = later_sweep.wait_for(250ms) !=
                              std::future_status::ready;

    // Stop must also be able to join the governor while the sweep remains
    // active; a background thread blocked in lock() cannot observe its stop.
    auto stop = std::async(std::launch::async, [&map]() {
        map.StopLevelLoadWorkers();
    });
    const bool governor_blocked = stop.wait_for(250ms) !=
                                  std::future_status::ready;
    sweep.unlock();
    later_sweep.wait();
    stop.wait();
    if (route_convoy || governor_blocked || !later_sweep.get()) {
        std::cerr << "governor rela convoyed the shared route freeze\n";
        return 1;
    }

    // Deferral is not cancellation. Once routing releases the freeze, the
    // next governor episode must converge to the same target.
    map.StartLevelLoadWorkers(0.0, 1ms, 0.0, 0.785, 0.05);
    const auto settle_deadline = std::chrono::steady_clock::now() + 2s;
    while (!map.GovernorSettled() &&
           std::chrono::steady_clock::now() < settle_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    map.StopLevelLoadWorkers();
    const auto after = map.GetLevelLayout();
    if (!map.GovernorSettled() || after.size() != 1 ||
        after[0].cfg.bitSpacePower != target_bsp ||
        after[0].cfg.lookaheadBits != target_la) {
        std::cerr << "deferred governor geometry did not converge: expected="
                  << target_bsp << '/' << target_la << " got="
                  << (after.empty() ? 0 : after[0].cfg.bitSpacePower) << '/'
                  << (after.empty() ? 0 : after[0].cfg.lookaheadBits) << '\n';
        return 1;
    }
    for (uint64_t hash : hashes) {
        const auto candidates = map.GetByHash(hash);
        if (std::find(candidates.begin(), candidates.end(), 0) ==
            candidates.end()) {
            std::cerr << "ordinary lazy governor widen lost a route\n";
            return 1;
        }
    }

    // Ordinary governor quotient growth uses the same parent-authority split
    // as the bottom regeneration, but without opening an alternate-width
    // epoch. Keep readers active across several successive quotient bits and
    // verify that every old/staging boundary remains visible.
    axiom::TRLMap lazy_map(uint64_t{1} << 10, 20, 4, 1, "", false);
    lazy_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> lazy_hashes;
    lazy_hashes.reserve(20000);
    uint64_t state = UINT64_C(0x6a09e667f3bcc909);
    for (size_t i = 0; i < 20000; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        lazy_hashes.push_back(state);
    }
    std::sort(lazy_hashes.begin(), lazy_hashes.end());
    lazy_map.PutHashBatch(lazy_hashes.data(), lazy_hashes.size(), 0,
                          std::string());
    std::atomic<bool> stop_reader{false};
    std::atomic<uint64_t> lazy_misses{0};
    std::thread reader([&] {
        size_t i = 0;
        while (!stop_reader.load(std::memory_order_acquire)) {
            const auto candidates = lazy_map.GetByHash(
                lazy_hashes[i++ % lazy_hashes.size()]);
            if (std::find(candidates.begin(), candidates.end(), 0) ==
                candidates.end()) {
                lazy_misses.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    lazy_map.StartLevelLoadWorkers(0.0, 1ms, 0.0, 0.785, 0.05);
    const uint32_t lazy_k = lazy_map.ContractKeffForLevel(
        0, lazy_hashes.size(), {}, false);
    const uint32_t lazy_bsp = axiom::TRLMap::MemoryOptimalBitSpacePower(
        lazy_hashes.size(), lazy_k);
    if (lazy_bsp <= 10) {
        lazy_map.StopLevelLoadWorkers();
        stop_reader.store(true, std::memory_order_release);
        reader.join();
        std::cerr << "ordinary lazy fixture did not require quotient growth\n";
        return 1;
    }
    const auto lazy_deadline = std::chrono::steady_clock::now() + 5s;
    while (!lazy_map.GovernorSettled() &&
           std::chrono::steady_clock::now() < lazy_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    lazy_map.StopLevelLoadWorkers();
    stop_reader.store(true, std::memory_order_release);
    reader.join();
    const auto lazy_after = lazy_map.GetLevelLayout();
    if (!lazy_map.GovernorSettled() || lazy_misses.load() != 0 ||
        lazy_after.size() != 1 ||
        lazy_after[0].cfg.bitSpacePower != lazy_bsp) {
        std::cerr << "ordinary lazy governor convergence/read failure bsp="
                  << (lazy_after.empty() ? 0
                                         : lazy_after[0].cfg.bitSpacePower)
                  << " expected=" << lazy_bsp
                  << " misses=" << lazy_misses.load() << '\n';
        return 1;
    }

    // A claimed compaction prepares only its presently active population and
    // then performs the quotient split through its own destination writes.
    // Keep the governor frozen for the whole simulated merge: no background
    // tail drain may be required for old/new routes to remain visible.
    axiom::TRLMap incoming_map(uint64_t{1} << 10, 20, 4, 1, "", false);
    incoming_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> resident_hashes(lazy_hashes.begin(),
                                          lazy_hashes.begin() + 10000);
    std::vector<uint64_t> incoming_hashes(lazy_hashes.begin() + 10000,
                                          lazy_hashes.end());
    incoming_map.PutHashBatch(resident_hashes.data(), resident_hashes.size(),
                              0, std::string());
    incoming_map.NotifyBucketCreated(1);
    constexpr uint32_t kIncomingK = 30;
    const uint64_t active_bound =
        resident_hashes.size() + incoming_hashes.size();
    const uint32_t incoming_bsp =
        axiom::TRLMap::MemoryOptimalBitSpacePower(active_bound, kIncomingK);
    incoming_map.MarkMergeTransition({0}, {0});
    uint64_t incoming_drain_hold = 0;
    const auto incoming_prepared =
        incoming_map.PrepareLevelForActiveIncoming(
            0, active_bound, kIncomingK, &incoming_drain_hold);
    if (incoming_prepared !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        incoming_drain_hold == 0 ||
        !incoming_map.GetMemoryBreakdown().migrating) {
        incoming_map.UnmarkMergeTransition({0}, {0});
        std::cerr << "active incoming migration was not published\n";
        return 1;
    }
    {
        auto freeze = incoming_map.AcquireSweepWidthFreeze();
        incoming_map.PutPublishedHashBatchWidthFrozen(
            incoming_hashes.data(), nullptr, incoming_hashes.size(),
            incoming_hashes.size(), 1, false, nullptr);
    }
    for (uint64_t hash : resident_hashes) {
        if (!HasValue(incoming_map.GetByHash(hash), 0)) {
            incoming_map.UnmarkMergeTransition({0}, {0});
            std::cerr << "active incoming split lost a resident route\n";
            return 1;
        }
    }
    for (uint64_t hash : incoming_hashes) {
        if (!HasValue(incoming_map.GetByHash(hash), 1)) {
            incoming_map.UnmarkMergeTransition({0}, {0});
            std::cerr << "active incoming split lost a new route\n";
            return 1;
        }
    }
    incoming_map.UnmarkMergeTransition({0}, {0});

    // An append and an empty-level reshape are independent of the old-parent
    // namespace being migrated at level 0. They must publish while the exact
    // compaction hold is still active, and migration completion must adopt
    // both changes rather than reverting them.
    axiom::TRLMap::LevelConfig appended;
    appended.bitSpacePower = 10;
    appended.lookaheadBits = 20;
    appended.valueBits = 2;
    appended.valueMin = 16;
    appended.valueMax = 19;
    auto append_level = std::async(std::launch::async,
        [&incoming_map, appended] { return incoming_map.AddLevel(appended); });
    if (append_level.wait_for(2s) != std::future_status::ready ||
        !append_level.get()) {
        std::cerr << "structural append did not publish during active migration\n";
        return 1;
    }
    if (!incoming_map.GetMemoryBreakdown().migrating ||
        incoming_map.GetLevelLayout().size() != 2) {
        std::cerr << "structural append disturbed active migration\n";
        return 1;
    }
    if (!incoming_map.ResizeEmptyLevel(1, 11, 19) ||
        !incoming_map.WidenLevelValueSpace(1, 8)) {
        std::cerr << "independent empty-level mutation did not publish\n";
        return 1;
    }
    const auto during_independent_mutation = incoming_map.GetLevelLayout();
    if (during_independent_mutation.size() != 2 ||
        during_independent_mutation[1].cfg.bitSpacePower != 11 ||
        during_independent_mutation[1].cfg.valueMax != 23) {
        std::cerr << "independent empty-level state not visible bsp="
                  << (during_independent_mutation.size() > 1
                          ? static_cast<unsigned>(
                                during_independent_mutation[1].cfg.bitSpacePower)
                          : 0)
                  << " value-max="
                  << (during_independent_mutation.size() > 1
                          ? during_independent_mutation[1].cfg.valueMax : 0)
                  << '\n';
        return 1;
    }
    uint64_t appended_hash = 0x5ac3d7e91b2468f0ULL;
    incoming_map.PutHashBatch(&appended_hash, 1, 23, std::string());
    if (!HasValue(incoming_map.GetByHash(appended_hash), 23)) {
        std::cerr << "appended level was not routable during migration\n";
        return 1;
    }
    if (!incoming_map.ReleaseActiveIncomingMigration(
            0, incoming_drain_hold)) {
        std::cerr << "active incoming migration ownership release failed\n";
        return 1;
    }
    incoming_map.StartLevelLoadWorkers(0.0, 1ms);
    const auto incoming_deadline = std::chrono::steady_clock::now() + 5s;
    while (incoming_map.GetMemoryBreakdown().migrating &&
           std::chrono::steady_clock::now() < incoming_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    incoming_map.StopLevelLoadWorkers();
    const auto incoming_after = incoming_map.GetLevelLayout();
    if (incoming_map.GetMemoryBreakdown().migrating ||
        incoming_after.size() != 2 ||
        incoming_after[0].cfg.bitSpacePower != incoming_bsp ||
        incoming_after[1].cfg.bitSpacePower != 11 ||
        incoming_after[1].cfg.valueMax != 23 ||
        incoming_map.GetLevelPackedEntryCount(0) != active_bound) {
        std::cerr << "active incoming migration did not settle exactly bsp="
                  << (incoming_after.empty()
                          ? 0 : incoming_after[0].cfg.bitSpacePower)
                  << " expected=" << incoming_bsp << " entries="
                  << incoming_map.GetLevelPackedEntryCount(0) << '\n';
        return 1;
    }
    if (!HasValue(incoming_map.GetByHash(appended_hash), 23)) {
        std::cerr << "migration completion reverted appended-level routes\n";
        return 1;
    }
    for (uint64_t hash : resident_hashes) {
        if (!HasValue(incoming_map.GetByHash(hash), 0)) {
            std::cerr << "settled active incoming split lost a resident route\n";
            return 1;
        }
    }
    for (uint64_t hash : incoming_hashes) {
        if (!HasValue(incoming_map.GetByHash(hash), 1)) {
            std::cerr << "settled active incoming split lost a new route\n";
            return 1;
        }
    }

    // A released cold tail must use every available lane in the shared route
    // pool instead of walking old parents on the single governor thread. The
    // fixture deliberately touches no parents after preparation, so the whole
    // migration is owned by the background drain.
    axiom::CompactionRoutePipeline drain_pipeline(4);
    axiom::TRLMap parallel_drain_map(
        uint64_t{1} << 14, 20, 4, 1, "", false);
    parallel_drain_map.SetInsertDeltaCap(0);
    parallel_drain_map.SetMigrationRoutePipeline(&drain_pipeline);
    std::vector<uint64_t> drain_hashes(
        lazy_hashes.begin(), lazy_hashes.begin() + 2000);
    parallel_drain_map.PutHashBatch(
        drain_hashes.data(), drain_hashes.size(), 0, std::string());
    parallel_drain_map.NotifyBucketCreated(1);
    constexpr uint64_t kParallelDrainBound = 200000;
    constexpr uint32_t kParallelDrainK = 30;
    const uint32_t parallel_drain_bsp =
        axiom::TRLMap::MemoryOptimalBitSpacePower(
            kParallelDrainBound, kParallelDrainK);
    if (parallel_drain_bsp <= 14) {
        std::cerr << "parallel drain fixture did not require quotient growth\n";
        return 1;
    }
    uint64_t parallel_drain_hold = 0;
    if (parallel_drain_map.PrepareLevelForActiveIncoming(
            0, kParallelDrainBound, kParallelDrainK,
            &parallel_drain_hold) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        parallel_drain_hold == 0) {
        std::cerr << "parallel cold-tail migration was not prepared\n";
        return 1;
    }
    if (!parallel_drain_map.ReleaseActiveIncomingMigration(
            0, parallel_drain_hold)) {
        std::cerr << "parallel cold-tail ownership release failed\n";
        return 1;
    }
    const auto route_stats_before = drain_pipeline.GetStats();
    parallel_drain_map.StartLevelLoadWorkers(0.0, 1ms);
    const auto parallel_drain_deadline =
        std::chrono::steady_clock::now() + 5s;
    while (parallel_drain_map.GetMemoryBreakdown().migrating &&
           std::chrono::steady_clock::now() < parallel_drain_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    parallel_drain_map.StopLevelLoadWorkers();
    const auto route_stats_after = drain_pipeline.GetStats();
    const auto parallel_drain_memory =
        parallel_drain_map.GetMemoryBreakdown();
    if (parallel_drain_map.GetMemoryBreakdown().migrating ||
        route_stats_after.submitted - route_stats_before.submitted != 4 ||
        route_stats_after.completed - route_stats_before.completed != 4 ||
        parallel_drain_memory.lazy_widen_drain_limit_bytes == 0 ||
        parallel_drain_memory.lazy_widen_drain_peak_bytes == 0 ||
        parallel_drain_memory.lazy_widen_drain_peak_bytes >
            parallel_drain_memory.lazy_widen_drain_limit_bytes ||
        parallel_drain_memory.lazy_widen_drain_max_parent_bytes >
            parallel_drain_memory.lazy_widen_drain_peak_bytes ||
        parallel_drain_map.GetLevelLayout()[0].cfg.bitSpacePower !=
            parallel_drain_bsp) {
        std::cerr << "cold tail did not drain through all route lanes"
                  << " submitted="
                  << (route_stats_after.submitted - route_stats_before.submitted)
                  << " completed="
                  << (route_stats_after.completed - route_stats_before.completed)
                  << " transient-peak="
                  << parallel_drain_memory.lazy_widen_drain_peak_bytes
                  << " transient-limit="
                  << parallel_drain_memory.lazy_widen_drain_limit_bytes
                  << " bsp="
                  << static_cast<unsigned>(
                         parallel_drain_map.GetLevelLayout()[0].cfg.bitSpacePower)
                  << " expected=" << parallel_drain_bsp << '\n';
        return 1;
    }
    for (uint64_t hash : drain_hashes) {
        if (!HasValue(parallel_drain_map.GetByHash(hash), 0)) {
            std::cerr << "parallel cold-tail drain lost a resident route\n";
            return 1;
        }
    }

    // Complete one entire old topology segment while the compaction hold is
    // still active. The governor may not drain the cold second segment yet,
    // but it must detach and RCU-reclaim the completed first segment instead
    // of retaining that 544-KiB skeleton until final promotion.
    axiom::TRLMap reclaim_map(uint64_t{1} << 23, 7, 1, 1, "", false);
    reclaim_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> reclaim_hashes;
    reclaim_hashes.reserve(4096);
    for (uint64_t chunk = 0; chunk < 4096; ++chunk) {
        const uint64_t slot = chunk << 10;
        reclaim_hashes.push_back(slot << (64 - 23));
    }
    reclaim_map.PutHashBatch(reclaim_hashes.data(), reclaim_hashes.size(),
                             0, std::string());
    reclaim_map.NotifyBucketCreated(1);
    reclaim_map.MarkMergeTransition({0}, {0});
    uint64_t reclaim_hold = 0;
    if (reclaim_map.PrepareLevelForActiveIncoming(
            0, 20000000, 30, &reclaim_hold) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        reclaim_hold == 0) {
        reclaim_map.UnmarkMergeTransition({0}, {0});
        std::cerr << "segment-reclaim migration was not prepared\n";
        return 1;
    }
    {
        auto freeze = reclaim_map.AcquireSweepWidthFreeze();
        reclaim_map.PutPublishedHashBatchWidthFrozen(
            reclaim_hashes.data(), nullptr, reclaim_hashes.size(),
            reclaim_hashes.size(), 1, false, nullptr);
    }
    const auto before_reclaim = reclaim_map.GetMemoryBreakdown();
    if (!before_reclaim.migrating || before_reclaim.main_table_bytes == 0 ||
        before_reclaim.migration_retirement_allocation_bytes == 0) {
        reclaim_map.UnmarkMergeTransition({0}, {0});
        std::cerr << "segment-reclaim fixture did not retain completed old segment\n";
        return 1;
    }
    reclaim_map.StartLevelLoadWorkers(0.0, 1ms);
    const auto reclaim_deadline = std::chrono::steady_clock::now() + 2s;
    axiom::TRLMap::MemoryBreakdown after_reclaim;
    do {
        std::this_thread::sleep_for(1ms);
        after_reclaim = reclaim_map.GetMemoryBreakdown();
    } while (after_reclaim.migration_old_segments_detached == 0 &&
             std::chrono::steady_clock::now() < reclaim_deadline);
    reclaim_map.StopLevelLoadWorkers();
    // Detachment precedes the RCU grace period and free-counter update.
    // Joining the worker completes reclamation; inspect that final state,
    // not the earlier snapshot that merely observed detachment.
    after_reclaim = reclaim_map.GetMemoryBreakdown();
    if (!after_reclaim.migrating ||
        after_reclaim.migration_old_segments_detached != 1 ||
        after_reclaim.migration_old_segment_bytes_detached !=
            after_reclaim.seg_bytes ||
        after_reclaim.main_table_bytes != 0 ||
        after_reclaim.seg_frees <= before_reclaim.seg_frees) {
        reclaim_map.UnmarkMergeTransition({0}, {0});
        std::cerr << "completed old segment was not progressively reclaimed"
                  << " detached="
                  << after_reclaim.migration_old_segments_detached
                  << " main-bytes=" << after_reclaim.main_table_bytes
                  << " frees-before=" << before_reclaim.seg_frees
                  << " frees-after=" << after_reclaim.seg_frees << '\n';
        return 1;
    }
    reclaim_map.UnmarkMergeTransition({0}, {0});
    if (!reclaim_map.ReleaseActiveIncomingMigration(0, reclaim_hold)) {
        std::cerr << "segment-reclaim ownership release failed\n";
        return 1;
    }
    reclaim_map.StartLevelLoadWorkers(0.0, 1ms);
    const auto reclaim_settle_deadline =
        std::chrono::steady_clock::now() + 5s;
    while (reclaim_map.GetMemoryBreakdown().migrating &&
           std::chrono::steady_clock::now() < reclaim_settle_deadline) {
        std::this_thread::sleep_for(1ms);
    }
    reclaim_map.StopLevelLoadWorkers();
    if (reclaim_map.GetMemoryBreakdown().migrating) {
        std::cerr << "segment-reclaim migration did not settle\n";
        return 1;
    }
    for (uint64_t hash : reclaim_hashes) {
        if (!HasValue(reclaim_map.GetByHash(hash), 0) ||
            !HasValue(reclaim_map.GetByHash(hash), 1)) {
            std::cerr << "segment-reclaim migration lost a route\n";
            return 1;
        }
    }

    // Width-only migration must not depend on the route pool it excludes.
    // Occupy every lane, keep point reads active, and force a populated
    // identity migration across four independently owned topology segments.
    axiom::CompactionRoutePipeline occupied_pool(4);
    axiom::TRLMap rela_map(uint64_t{1} << 24, 8, 1, 1, "", false);
    rela_map.SetInsertDeltaCap(0);
    rela_map.SetMigrationRoutePipeline(&occupied_pool);
    std::vector<uint64_t> rela_hashes;
    for (size_t i = 0; i < 200000; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        rela_hashes.push_back(state);
    }
    std::sort(rela_hashes.begin(), rela_hashes.end());
    rela_map.PutHashBatch(rela_hashes.data(), rela_hashes.size(), 0, std::string());
    std::promise<void> release_pool;
    auto released = release_pool.get_future().share();
    std::atomic<size_t> occupied{0};
    const auto occupied_batch = occupied_pool.CreateBatch();
    for (size_t lane = 0; lane < 4; ++lane) {
        occupied_pool.Submit(occupied_batch, [&] {
            occupied.fetch_add(1, std::memory_order_release);
            released.wait();
        });
    }
    while (occupied.load(std::memory_order_acquire) != 4)
        std::this_thread::yield();
    std::atomic<bool> rela_reader_stop{false};
    std::atomic<uint64_t> rela_read_misses{0};
    std::thread rela_reader([&] {
        size_t next = 0;
        while (!rela_reader_stop.load(std::memory_order_acquire)) {
            if (!HasValue(rela_map.GetByHash(rela_hashes[next++ % rela_hashes.size()]), 0))
                rela_read_misses.fetch_add(1, std::memory_order_relaxed);
        }
    });
    auto rela_future = std::async(std::launch::async, [&] {
        return rela_map.WidenLevelValueSpace(0, 4);
    });
    const bool rela_blocked = rela_future.wait_for(5s) != std::future_status::ready;
    release_pool.set_value();
    occupied_pool.Wait(occupied_batch);
    const bool rela_ok = rela_future.get();
    rela_reader_stop.store(true, std::memory_order_release);
    rela_reader.join();
    const auto rela_memory = occupied_pool.GetRouteMemoryStats();
    if (rela_blocked || !rela_ok || rela_read_misses.load() != 0 ||
        rela_map.GetMemoryBreakdown().migrating ||
        rela_map.GetLevelPackedEntryCount(0) != rela_hashes.size() ||
        rela_map.GetLevelLayout()[0].cfg.valueBits != 2 ||
        occupied_pool.GetStats().submitted != 4 ||
        rela_memory.map_transient_reserved_peak_bytes == 0 ||
        rela_memory.map_transient_reserved_peak_bytes > (8ULL << 20) ||
        rela_memory.gate_reserved_live_bytes != 0) {
        std::cerr << "parallel width migration failed: blocked=" << rela_blocked
                  << " misses=" << rela_read_misses.load()
                  << " peak=" << rela_memory.map_transient_reserved_peak_bytes << '\n';
        return 1;
    }
    for (uint64_t hash : rela_hashes) {
        if (!HasValue(rela_map.GetByHash(hash), 0)) {
            std::cerr << "parallel width migration lost a resident route\n";
            return 1;
        }
    }
    rela_map.PutHashBatch(rela_hashes.data(), rela_hashes.size(), 3, std::string());
    for (uint64_t hash : rela_hashes) {
        if (!HasValue(rela_map.GetByHash(hash), 3)) {
            std::cerr << "parallel width migration lost a widened value\n";
            return 1;
        }
    }

    std::cout << "TRLMap governor freeze test passed\n";
    return 0;
}
