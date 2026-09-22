#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <random>
#include <thread>
#include <vector>

namespace {
bool Has(axiom::TRLMap& map, uint64_t hash, uint16_t value) {
    const auto found = map.GetByHash(hash);
    return std::find(found.begin(), found.end(), value) != found.end();
}

bool Check(unsigned promoted, unsigned k_growth) {
    using Result = axiom::TRLMap::RegenerationCapacityResult;
    constexpr uint32_t kTarget = 37;
    constexpr size_t kCount = 2048;
    const uint32_t old_k = kTarget - k_growth;
    const uint32_t target_bsp =
        axiom::TRLMap::MemoryOptimalBitSpacePower(2 * kCount, kTarget);
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = target_bsp - promoted;
    cfg.lookaheadBits = old_k - cfg.bitSpacePower;
    cfg.valueBits = 1;
    cfg.valueMin = 0;
    cfg.valueMax = 1;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    std::mt19937_64 random(0x46524553484bULL);
    std::vector<uint64_t> resident(kCount), incoming(kCount);
    for (auto& hash : resident) hash = random();
    for (auto& hash : incoming) hash = random();
    // Same hash in both runs is two physical routes, not an excuse to drop one.
    incoming[0] = resident[0];
    map.NotifyBucketCreated(0);
    map.PutHashBatch(resident.data(), resident.size(), 0, "");
    map.MarkMergeTransition({0}, {0});
    map.NotifyBucketCreated(1);  // Production allocation callback, before prepare.
    for (uint16_t invalid : {uint16_t{0}, uint16_t{2}}) {
        uint64_t refused_hold = 123;
        if (map.PrepareLevelForActiveIncoming(
                0, 2 * kCount, kTarget, &refused_hold, invalid) !=
                Result::kImpossible || refused_hold != 0 ||
            map.GetValueWidth(0) != cfg.lookaheadBits) return false;
    }
    if (promoted != 0 || k_growth != 0) {
        // A held sweep must cause a non-mutating retry, not queue an exclusive
        // writer or publish half of the fresh-width transition.
        std::atomic<bool> held{false}, release{false};
        std::thread owner([&] {
            auto freeze = map.AcquireSweepWidthFreeze();
            held.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        });
        while (!held.load(std::memory_order_acquire)) std::this_thread::yield();
        uint64_t refused_hold = 123;
        const auto refused = map.PrepareLevelForActiveIncoming(
            0, 2 * kCount, kTarget, &refused_hold, 1);
        release.store(true, std::memory_order_release);
        owner.join();
        if (refused != Result::kDeferred || refused_hold != 0 ||
            map.GetMemoryBreakdown().migrating ||
            map.GetValueWidth(1) != cfg.lookaheadBits) return false;
    }
    uint64_t hold = 0;
    if (map.PrepareLevelForActiveIncoming(
            0, 2 * kCount, kTarget, &hold, 1) != Result::kReady) {
        std::cerr << "fresh incoming preparation failed\n";
        return false;
    }
    map.NotifyBucketCreated(1);  // CompactRuns repeats the notification.
    if (hold != 0) {
        uint64_t refused_hold = 123;
        if (map.PrepareLevelForActiveIncoming(
                0, 2 * kCount, kTarget, &refused_hold, 1) != Result::kDeferred ||
            refused_hold != 0 || map.ReleaseActiveIncomingMigration(0, hold + 1))
            return false;
    }
    const auto level = map.GetLevelLayout()[0];
    const auto before = map.GetMemoryBreakdown();
    if (level.cfg.bitSpacePower != target_bsp ||
        level.cfg.bitSpacePower + level.cfg.lookaheadBits != kTarget ||
        map.GetValueWidth(0) + target_bsp != old_k ||
        map.GetValueWidth(1) + target_bsp != kTarget ||
        before.staging_entries != 0 ||
        before.migrating != (promoted != 0 || k_growth != 0)) {
        std::cerr << "fresh incoming width mismatch: promoted=" << promoted
                  << " growth=" << k_growth << " target=" << kTarget
                  << " field=" << unsigned(level.cfg.bitSpacePower) << '/'
                  << unsigned(level.cfg.lookaheadBits)
                  << " resident-width=" << unsigned(map.GetValueWidth(0))
                  << " fresh-width=" << unsigned(map.GetValueWidth(1)) << '\n';
        return false;
    }
    const uint64_t overlap = map.PublishedRelocationMapTransientUpperBound(
        0, 0, 1, {0});
    if (overlap == 0 || overlap > (8u << 20)) return false;

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> misses{0};
    std::thread reader([&] {
        size_t i = 0;
        while (!stop.load(std::memory_order_acquire))
            if (!Has(map, resident[i++ % resident.size()], 0)) ++misses;
    });
    std::sort(incoming.begin(), incoming.end());
    for (size_t begin = 0; begin < incoming.size(); begin += 128) {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(incoming.data() + begin, nullptr,
            128, 128, 1, false, nullptr);
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    if (misses != 0 ||
        (hold != 0 && !map.ReleaseActiveIncomingMigration(0, hold))) return false;
    map.UnmarkMergeTransition({0}, {0});
    if (!map.SettleReleasedMigrationForSource(0)) return false;
    const auto settled = map.GetMemoryBreakdown();
    if (settled.migrating || settled.staging_entries != 0 ||
        settled.duplicate_entries != 0 ||
        settled.lazy_widen_drain_peak_bytes > settled.lazy_widen_drain_limit_bytes)
        return false;
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({0}) != kCount ||
            map.CountPackedEntriesForValuesWidthFrozen({1}) != kCount) return false;
    }
    for (uint64_t hash : resident)
        if (!Has(map, hash, 0)) return false;
    for (uint64_t hash : incoming) {
        if (!Has(map, hash, 1)) return false;
        // Differ only in the final newly required fingerprint bit: a stale-K
        // writer always accepts this query, whereas the fresh run must not.
        const uint64_t probe = hash ^ (uint64_t{1} << (64 - kTarget));
        const bool collision = std::any_of(incoming.begin(), incoming.end(),
            [&](uint64_t other) { return (other >> (64 - kTarget)) ==
                                            (probe >> (64 - kTarget)); });
        if (Has(map, probe, 1) != collision) {
            std::cerr << "fresh run failed exact K-prefix discrimination\n";
            return false;
        }
    }
    if (map.GetValueWidth(0) + target_bsp != old_k ||
        map.GetValueWidth(1) + target_bsp != kTarget) return false;
    // Packed checkpoint bytes retain the two different per-value encodings;
    // restoring their known-width ledger must preserve reads and fresh FPR.
    const auto final_level = map.GetLevelLayout()[0];
    axiom::TRLMap restored(std::vector<axiom::TRLMap::LevelConfig>{final_level.cfg});
    restored.NotifyBucketCreatedCapped(0, old_k, false);
    restored.NotifyBucketCreated(1);
    for (uint64_t chunk = 0; chunk < final_level.chunkCount; ++chunk) {
        std::vector<uint8_t> bytes(map.GetSerializedChunkSize(chunk));
        if (map.SerializeChunk(chunk, bytes.data(), bytes.size()) != bytes.size() ||
            !restored.DeserializeChunk(chunk, bytes.data(), bytes.size())) return false;
    }
    for (uint64_t hash : resident)
        if (!Has(restored, hash, 0)) return false;
    for (uint64_t hash : incoming) {
        const uint64_t probe = hash ^ (uint64_t{1} << (64 - kTarget));
        if (!Has(restored, hash, 1) || Has(restored, probe, 1) != Has(map, probe, 1))
            return false;
    }
    std::cout << "fresh incoming PASS promoted=" << promoted
              << " growth=" << k_growth << '\n';
    return true;
}
}  // namespace

int main() {
    // The first case reproduces the measured 5B K35->K37 / three-bit jump.
    for (unsigned promoted : {3u, 1u, 0u})
        for (unsigned growth : {2u, 1u, 0u})
            if (!Check(promoted, growth)) return 1;
}
