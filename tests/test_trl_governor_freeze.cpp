#include "trl_map.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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
    const uint32_t target_la = std::clamp<uint32_t>(
        target_k > before[0].cfg.bitSpacePower
            ? target_k - before[0].cfg.bitSpacePower
            : 1u,
        1u, std::min<uint32_t>(56u, 64u - before[0].cfg.bitSpacePower));
    map.StopLevelLoadWorkers();
    sizing_sweep.unlock();
    if (target_la == before[0].cfg.lookaheadBits) {
        std::cerr << "governor freeze test did not create a rela target\n";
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
        after[0].cfg.lookaheadBits != target_la) {
        std::cerr << "deferred governor rela did not converge: expected la="
                  << target_la << " got="
                  << (after.empty() ? 0 : after[0].cfg.lookaheadBits) << '\n';
        return 1;
    }

    std::cout << "TRLMap governor freeze test passed\n";
    return 0;
}
