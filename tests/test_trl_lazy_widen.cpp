#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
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
    constexpr uint16_t kBottom = 11;
    constexpr uint32_t kBottomLevel = 0;
    axiom::TRLMap::LevelConfig upper;
    upper.bitSpacePower = 14;
    upper.lookaheadBits = 6;  // K=20 raises the bottom's K=19 contract by one.
    upper.valueBits = 1;
    upper.valueMin = 12;
    upper.valueMax = 13;
    axiom::TRLMap::LevelConfig bottom;
    bottom.bitSpacePower = 14;
    bottom.lookaheadBits = 5;
    bottom.valueBits = 0;
    bottom.valueMin = kBottom;
    bottom.valueMax = kBottom;

    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!map.AddLevel(upper)) {
        std::cerr << "could not add higher-K physical level\n";
        return 1;
    }
    map.SetInsertDeltaCap(0);

    constexpr size_t kRoutes = 15000;
    std::vector<uint64_t> hashes;
    hashes.reserve(kRoutes);
    std::mt19937_64 rng(0x4c415a5957494445ULL);
    for (size_t i = 0; i < kRoutes; ++i) hashes.push_back(rng());
    map.PutHashBatch(hashes.data(), hashes.size(), kBottom, std::string());

    if (!map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, hashes.size())) {
        std::cerr << "could not begin lazy stable-bottom widen\n";
        return 1;
    }
    const auto pending = map.GetLevelLayout();
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        const unsigned child_bits = map.MinChunkPrefixBitsWidthFrozen({kBottom});
        const unsigned parent_bits = map.MinChunkPrefixBitsWidthFrozen({kBottom}, true);
        if (child_bits != parent_bits + 1) {
            std::cerr << "streaming domains must include whole lazy parents\n";
            return 1;
        }
    }
    if (pending.size() != 2 ||
        pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        pending[kBottomLevel].cfg.lookaheadBits != 5 ||
        pending[kBottomLevel].minValueWidth != 5 ||
        pending[kBottomLevel].cfg.alt_width != 4 ||
        !pending[kBottomLevel].cfg.alt_width_active ||
        !map.ValueWidthRefreshActive(kBottom)) {
        std::cerr << "lazy successor geometry/epoch not visible\n";
        return 1;
    }
    // Independent geometry changes on an unrelated empty level publish while
    // the bottom parent-authority epoch remains live. Completion must adopt
    // them instead of replacing either snapshot.
    if (!map.ResizeEmptyLevel(1, upper.bitSpacePower,
                             upper.lookaheadBits) ||
        !map.ResizeEmptyLevel(1, upper.bitSpacePower + 1,
                              upper.lookaheadBits - 1)) {
        std::cerr << "unrelated empty-level geometry did not publish\n";
        return 1;
    }
    if (!map.WidenLevelValueSpace(1, 4)) {
        std::cerr << "unrelated empty-level value space did not publish\n";
        return 1;
    }
    const auto still_pending = map.GetLevelLayout();
    if (still_pending.size() != 2 ||
        still_pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        !still_pending[kBottomLevel].cfg.alt_width_active ||
        still_pending[1].cfg.bitSpacePower != upper.bitSpacePower + 1 ||
        still_pending[1].cfg.lookaheadBits != upper.lookaheadBits - 1 ||
        still_pending[1].cfg.valueMax != upper.valueMin + 3) {
        std::cerr << "unrelated geometry replaced lazy migration snapshot\n";
        return 1;
    }
    const auto migration_memory = map.GetMemoryBreakdown();
    if (!migration_memory.migrating || migration_memory.staging_entries != 0) {
        std::cerr << "lazy widen copied routes before first touch\n";
        return 1;
    }

    // Hash order is also old-parent order.  Refresh one half first and verify
    // readers can cross the mixed old/successor authority boundary with no
    // misses before the remaining parents have been touched.
    std::sort(hashes.begin(), hashes.end());
    const size_t mid = hashes.size() / 2;
    auto relocate = [&](size_t begin, size_t end) {
        std::vector<uint64_t> batch(hashes.begin() + begin,
                                    hashes.begin() + end);
        std::vector<uint8_t> provenance(batch.size(), 1);
        {
            auto freeze = map.AcquireSweepWidthFreeze();
            const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
                batch.data(), provenance.data(), batch.size(), 1,
                kBottom, std::vector<uint16_t>{kBottom});
            if (stats.source_routes != batch.size() ||
                stats.reused_routes != batch.size() ||
                stats.refreshed_routes != batch.size() ||
                stats.inserted_routes != 0 || stats.removed_routes != 0) {
                std::cerr << "unexpected lazy relocation accounting\n";
                return false;
            }
        }
        return true;
    };
    if (!relocate(0, mid)) return 1;
    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing across lazy authority boundary\n";
            return 1;
        }
    }

    // Adjacent ranges can land in the same old parent at a cut.  Let four
    // relocation workers race those claims while readers continuously sample
    // both already-migrated and still-old parents.
    std::atomic<bool> stop_readers{false};
    std::atomic<uint64_t> missing{0};
    std::thread reader([&] {
        std::mt19937_64 rr(0x524541444552ULL);
        while (!stop_readers.load(std::memory_order_acquire)) {
            const uint64_t hash = hashes[rr() % hashes.size()];
            if (!HasValue(map.GetByHash(hash), kBottom))
                missing.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::atomic<bool> workers_ok{true};
    std::vector<std::thread> workers;
    for (size_t part = 0; part < 4; ++part) {
        const size_t begin = mid + (hashes.size() - mid) * part / 4;
        const size_t end = mid + (hashes.size() - mid) * (part + 1) / 4;
        workers.emplace_back([&, begin, end] {
            if (!relocate(begin, end))
                workers_ok.store(false, std::memory_order_release);
        });
    }
    for (auto& worker : workers) worker.join();
    stop_readers.store(true, std::memory_order_release);
    reader.join();
    if (!workers_ok.load(std::memory_order_acquire) ||
        missing.load(std::memory_order_relaxed) != 0) {
        std::cerr << "concurrent lazy split/read failure missing="
                  << missing.load(std::memory_order_relaxed) << '\n';
        return 1;
    }

    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after concurrent lazy split\n";
            return 1;
        }
    }

    map.FinishValueWidthRefresh(kBottom);
    const auto settled = map.GetMemoryBreakdown();
    const auto settled_layout = map.GetLevelLayout();
    if (settled.migrating || settled.staging_entries != 0 ||
        map.ValueWidthRefreshActive(kBottom) || settled_layout.size() != 2 ||
        settled_layout[1].cfg.bitSpacePower != upper.bitSpacePower + 1 ||
        settled_layout[1].cfg.lookaheadBits != upper.lookaheadBits - 1 ||
        settled_layout[1].cfg.valueMax != upper.valueMin + 3) {
        std::cerr << "lazy widen did not settle/retire staging ownership\n";
        return 1;
    }
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({kBottom}) != kRoutes) {
            std::cerr << "lazy widen route conservation failed\n";
            return 1;
        }
    }
    for (uint64_t hash : hashes) {
        if (!HasValue(map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after lazy widen completion\n";
            return 1;
        }
    }

    // Completion must also own the cold-parent case: a fold is allowed to
    // emit only a narrow hash interval, so parents outside that interval have
    // no demand-side worker to claim them.  Finish performs that bounded tail
    // directly into the same successor, without a shadow population or a
    // second unification copy.
    axiom::TRLMap tail_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!tail_map.AddLevel(upper)) {
        std::cerr << "could not add tail higher-K level\n";
        return 1;
    }
    tail_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> tail_hashes(hashes.begin(), hashes.begin() + 1000);
    for (uint64_t& hash : tail_hashes) {
        hash &= UINT64_C(0x0fffffffffffffff);  // one old parent only
    }
    tail_map.PutHashBatch(tail_hashes.data(), tail_hashes.size(), kBottom,
                          std::string());
    if (!tail_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, kRoutes)) {
        std::cerr << "could not begin tail lazy widen\n";
        return 1;
    }
    std::sort(tail_hashes.begin(), tail_hashes.end());
    {
        std::vector<uint64_t> batch = tail_hashes;
        std::vector<uint8_t> provenance(batch.size(), 1);
        auto freeze = tail_map.AcquireSweepWidthFreeze();
        const auto stats = tail_map.RelocatePublishedHashBatchWidthFrozen(
            batch.data(), provenance.data(), batch.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != batch.size()) {
            std::cerr << "tail fixture did not refresh touched routes\n";
            return 1;
        }
    }
    tail_map.FinishValueWidthRefresh(kBottom);
    {
        auto freeze = tail_map.AcquireSweepWidthFreeze();
        if (tail_map.CountPackedEntriesForValuesWidthFrozen({kBottom}) !=
            tail_hashes.size()) {
            std::cerr << "tail completion route conservation failed\n";
            return 1;
        }
    }
    for (uint64_t hash : tail_hashes) {
        if (!HasValue(tail_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after lazy tail completion\n";
            return 1;
        }
    }

    // A bottom may cross more than one quotient-capacity boundary between
    // full-hash folds. Publish the complete jump in one parent namespace: a
    // one-bit successor would remain above the requested fill target and used
    // to make preparation abort at scale.
    axiom::TRLMap::LevelConfig jump_bottom;
    jump_bottom.bitSpacePower = 10;
    jump_bottom.lookaheadBits = 6;
    jump_bottom.valueBits = 0;
    jump_bottom.valueMin = kBottom;
    jump_bottom.valueMax = kBottom;
    axiom::TRLMap jump_map(
        std::vector<axiom::TRLMap::LevelConfig>{jump_bottom});
    jump_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> jump_hashes(hashes.begin(), hashes.begin() + 700);
    jump_map.PutHashBatch(jump_hashes.data(), jump_hashes.size(), kBottom,
                          std::string());
    uint32_t jump_keff = 0;
    if (jump_map.PrepareLevelCapacityForRegeneration(
            0, 2500, 0.785, 20, &jump_keff) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        jump_keff != 20) {
        std::cerr << "multi-bit bottom capacity preparation failed\n";
        return 1;
    }
    const auto jump_pending = jump_map.GetLevelLayout();
    const auto jump_memory = jump_map.GetMemoryBreakdown();
    if (jump_pending.size() != 1 ||
        jump_pending[0].cfg.bitSpacePower != 12 ||
        jump_pending[0].cfg.lookaheadBits != 8 ||
        jump_pending[0].cfg.alt_width != 4 ||
        !jump_pending[0].cfg.alt_width_active ||
        !jump_memory.migrating || jump_memory.staging_entries != 0) {
        std::cerr << "multi-bit bottom successor geometry is wrong\n";
        return 1;
    }
    std::sort(jump_hashes.begin(), jump_hashes.end());
    {
        std::vector<uint8_t> provenance(jump_hashes.size(), 1);
        auto freeze = jump_map.AcquireSweepWidthFreeze();
        const auto stats = jump_map.RelocatePublishedHashBatchWidthFrozen(
            jump_hashes.data(), provenance.data(), jump_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != jump_hashes.size()) {
            std::cerr << "multi-bit bottom refresh lost routes\n";
            return 1;
        }
    }
    jump_map.FinishValueWidthRefresh(kBottom);
    const auto jump_settled = jump_map.GetMemoryBreakdown();
    if (jump_settled.migrating || jump_settled.staging_entries != 0) {
        std::cerr << "multi-bit bottom migration did not settle\n";
        return 1;
    }
    for (uint64_t hash : jump_hashes) {
        if (!HasValue(jump_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after multi-bit bottom completion\n";
            return 1;
        }
    }

    // K growth is an independent reason to open the same lazy quotient epoch.
    // The resident table is deliberately far below its capacity threshold, so
    // this cannot pass by accidentally exercising the capacity trigger.
    axiom::TRLMap k_only_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!k_only_map.AddLevel(upper)) {
        std::cerr << "could not add K-only higher-K level\n";
        return 1;
    }
    k_only_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> k_only_hashes(hashes.begin(), hashes.begin() + 1000);
    k_only_map.PutHashBatch(k_only_hashes.data(), k_only_hashes.size(),
                            kBottom, std::string());
    if (!k_only_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 0.785, 20)) {
        std::cerr << "K-only growth did not begin lazy widen\n";
        return 1;
    }
    uint32_t prepared_keff = 0;
    const auto advanced_intent =
        k_only_map.PrepareLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 0.785, 21,
            &prepared_keff);
    if (advanced_intent !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        prepared_keff != 20) {
        std::cerr << "published K intent was confused with a missing intent\n";
        return 1;
    }
    if (k_only_map.PrepareLevelCapacityForRegeneration(
            1, 1, 0.785, 20, nullptr) !=
        axiom::TRLMap::RegenerationCapacityResult::kDeferred) {
        std::cerr << "occupied migration namespace was not reported deferred\n";
        return 1;
    }
    const auto k_only_pending = k_only_map.GetLevelLayout();
    const auto k_only_memory = k_only_map.GetMemoryBreakdown();
    if (k_only_pending[kBottomLevel].cfg.bitSpacePower != 15 ||
        k_only_pending[kBottomLevel].cfg.lookaheadBits != 5 ||
        k_only_pending[kBottomLevel].cfg.alt_width != 4 ||
        !k_only_pending[kBottomLevel].cfg.alt_width_active ||
        !k_only_memory.migrating || k_only_memory.staging_entries != 0) {
        std::cerr << "K-only successor was not prepared without route replay\n";
        return 1;
    }
    std::sort(k_only_hashes.begin(), k_only_hashes.end());
    {
        std::vector<uint8_t> provenance(k_only_hashes.size(), 1);
        auto freeze = k_only_map.AcquireSweepWidthFreeze();
        const auto stats = k_only_map.RelocatePublishedHashBatchWidthFrozen(
            k_only_hashes.data(), provenance.data(), k_only_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != k_only_hashes.size()) {
            std::cerr << "K-only fold did not replenish touched routes\n";
            return 1;
        }
    }
    k_only_map.FinishValueWidthRefresh(kBottom);
    for (uint64_t hash : k_only_hashes) {
        if (!HasValue(k_only_map.GetByHash(hash), kBottom)) {
            std::cerr << "route missing after K-only lazy completion\n";
            return 1;
        }
    }
    // The advanced target observed above belongs to the next fold. Once the
    // prepared K=20 epoch commits, that next fold can stage K=21 normally.
    prepared_keff = 0;
    if (k_only_map.PrepareLevelCapacityForRegeneration(
            kBottomLevel, k_only_hashes.size(), 0.785, 21,
            &prepared_keff) !=
            axiom::TRLMap::RegenerationCapacityResult::kReady ||
        prepared_keff != 21) {
        std::cerr << "next K epoch was not prepared after prior completion\n";
        return 1;
    }
    {
        std::vector<uint8_t> provenance(k_only_hashes.size(), 1);
        auto freeze = k_only_map.AcquireSweepWidthFreeze();
        const auto stats = k_only_map.RelocatePublishedHashBatchWidthFrozen(
            k_only_hashes.data(), provenance.data(), k_only_hashes.size(), 1,
            kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != k_only_hashes.size()) {
            std::cerr << "next K epoch did not replenish touched routes\n";
            return 1;
        }
    }
    k_only_map.FinishValueWidthRefresh(kBottom);

    // Stable-bottom debt is measured from the last full-hash regeneration
    // floor, not from an assumed one-bit bound on database growth between
    // folds.  Drive the distinct sketch far enough to advance global K by
    // multiple epochs while the stable population remains at K=21.  This is
    // pending causal debt; falling below the witnessed floor is hard drift.
    std::vector<uint64_t> epoch_hashes(300000);
    for (uint64_t& hash : epoch_hashes) hash = rng();
    axiom::TRLMap::LevelConfig epoch_bottom = bottom;
    epoch_bottom.bitSpacePower = 18;
    epoch_bottom.lookaheadBits = 3;  // witnessed K=21
    axiom::TRLMap epoch_map(
        std::vector<axiom::TRLMap::LevelConfig>{epoch_bottom}, 1, "", false,
        0.05, 0.785, 21);
    epoch_map.SetInsertDeltaCap(0);
    epoch_map.PutHashBatch(epoch_hashes.data(), epoch_hashes.size(), kBottom,
                           std::string());
    epoch_map.StartLevelLoadWorkers(0.0, std::chrono::milliseconds(100), 0.0, 0.785,
                                    0.05, [] { return true; });
    const std::string pending_diag = epoch_map.DrainDiagString();
    epoch_map.StopLevelLoadWorkers();
    if (pending_diag.find("K_FIELD_DRIFT_LEVELS=0") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_LEVELS=1") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_BITS=2") == std::string::npos ||
        pending_diag.find("K_FIELD_PENDING_MAX_BITS=2") == std::string::npos) {
        std::cerr << "multi-epoch stable-bottom debt was misclassified: "
                  << pending_diag << '\n';
        return 1;
    }

    axiom::TRLMap drift_map(
        std::vector<axiom::TRLMap::LevelConfig>{epoch_bottom}, 1, "", false,
        0.05, 0.785, 22);
    drift_map.SetInsertDeltaCap(0);
    drift_map.PutHashBatch(epoch_hashes.data(), epoch_hashes.size(), kBottom,
                           std::string());
    drift_map.StartLevelLoadWorkers(0.0, std::chrono::milliseconds(100), 0.0, 0.785,
                                    0.05, [] { return true; });
    const std::string drift_diag = drift_map.DrainDiagString();
    drift_map.StopLevelLoadWorkers();
    if (drift_diag.find("K_FIELD_DRIFT_LEVELS=1") == std::string::npos ||
        drift_diag.find("K_FIELD_PENDING_LEVELS=0") == std::string::npos) {
        std::cerr << "below-floor stable-bottom drift was not rejected: "
                  << drift_diag << '\n';
        return 1;
    }

    // Metadata published for an unrelated level while the bottom successor is
    // visible must survive final promotion without mutating that RCU-visible
    // successor in place.
    axiom::TRLMap metadata_map(
        std::vector<axiom::TRLMap::LevelConfig>{bottom});
    if (!metadata_map.AddLevel(upper)) {
        std::cerr << "could not add metadata higher-K level\n";
        return 1;
    }
    metadata_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> metadata_hashes = hashes;
    metadata_map.PutHashBatch(metadata_hashes.data(), metadata_hashes.size(),
                              kBottom, std::string());
    if (!metadata_map.EnsureLevelCapacityForRegeneration(
            kBottomLevel, metadata_hashes.size())) {
        std::cerr << "could not begin metadata lazy widen\n";
        return 1;
    }
    metadata_map.SetLevelReadSuppressed(1, true);
    metadata_map.SetValueReadSuppressed(12, true);
    std::sort(metadata_hashes.begin(), metadata_hashes.end());
    {
        std::vector<uint8_t> provenance(metadata_hashes.size(), 1);
        auto freeze = metadata_map.AcquireSweepWidthFreeze();
        const auto stats = metadata_map.RelocatePublishedHashBatchWidthFrozen(
            metadata_hashes.data(), provenance.data(), metadata_hashes.size(),
            1, kBottom, std::vector<uint16_t>{kBottom});
        if (stats.refreshed_routes != metadata_hashes.size()) {
            std::cerr << "metadata fixture did not replenish bottom routes\n";
            return 1;
        }
    }
    metadata_map.FinishValueWidthRefresh(kBottom);
    const auto metadata_layout = metadata_map.GetLevelLayout();
    if (metadata_layout.size() != 2 ||
        !metadata_layout[1].cfg.read_suppressed ||
        (metadata_layout[1].cfg.read_suppressed_values & 1u) == 0) {
        std::cerr << "concurrent upper metadata lost at lazy promotion\n";
        return 1;
    }
    for (uint64_t hash : metadata_hashes) {
        if (!HasValue(metadata_map.GetByHash(hash), kBottom)) {
            std::cerr << "metadata promotion lost replenished bottom route\n";
            return 1;
        }
    }

    std::cout << "TRLMap lazy stable-bottom widen test passed\n";
    return 0;
}
