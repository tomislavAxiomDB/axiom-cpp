// Generation-birth of a structurally empty level must not wait behind
// unrelated route work.
//
// Production layout: the four L0 generation levels are physically FIRST in
// the TRLMap slot space and every merge destination lies after them. A merge
// (a) holds the map-wide width freeze shared for its whole route transfer and
// (b) usually runs a lazy widen of its destination level, whose old-parent
// namespace may not move while it is in flight. The old birth path retried
// ResizeEmptyLevel every millisecond until the merge retired (measured 3.3 s
// in the 2026-09-15 reservation episode) while holding the generation-birth
// mutex, so every flush coordinator stopped and the foreground stalled on set
// reservation.
//
// This gate holds each of those two conditions deliberately and proves:
//   * the old ResizeEmptyLevel API still refuses (documents the dependency);
//   * BirthEmptyLevel settles on the calling thread with an encoding-only
//     birth: slot count kept, K == bsp + la preserved, no base moves, the
//     migration snapshot untouched;
//   * an undersized recycled slot is NOT silently accepted (it still needs
//     the exclusive resize, so it reports the refusal for the caller's retry);
//   * the quiet-map exclusive path is unchanged (resizes, moves later bases);
//   * routes inserted under the encoding-only geometry are readable, the
//     migration completes and adopts the independent birth, and route
//     conservation holds on the migrated level.
#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <thread>
#include <vector>

namespace {

using Birth = axiom::TRLMap::EmptyLevelBirth;

bool HasValue(const std::vector<uint16_t>& candidates, uint16_t value) {
    return std::find(candidates.begin(), candidates.end(), value) !=
           candidates.end();
}

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "FAIL line " << __LINE__ << ": " << msg << '\n';     \
            return 1;                                                         \
        }                                                                     \
    } while (0)

}  // namespace

int main() {
    constexpr uint16_t kBottom = 12;
    constexpr uint16_t kL0Value = 3;
    constexpr uint32_t kL0 = 0;
    constexpr uint32_t kBottomLevel = 1;
    constexpr size_t kRoutes = 15000;

    // L0-like recycled generation slot physically before the bottom level,
    // both at K = 20.
    axiom::TRLMap::LevelConfig l0;
    l0.bitSpacePower = 12;
    l0.lookaheadBits = 8;
    l0.valueBits = 3;
    l0.valueMin = 0;
    l0.valueMax = 7;
    axiom::TRLMap::LevelConfig bottom;
    bottom.bitSpacePower = 14;
    bottom.lookaheadBits = 6;
    bottom.valueBits = 0;
    bottom.valueMin = kBottom;
    bottom.valueMax = kBottom;

    // ---- Part A: quiet map, the exclusive path is unchanged -------------
    {
        axiom::TRLMap quiet(std::vector<axiom::TRLMap::LevelConfig>{l0, bottom});
        quiet.SetInsertDeltaCap(0);
        const auto before = quiet.GetLevelLayout();
        CHECK(before.size() == 2 && before[kBottomLevel].baseSlot == (1ull << 12),
              "unexpected initial layout");
        CHECK(quiet.BirthEmptyLevel(kL0, 12, 8) == Birth::kAlreadyThere,
              "identical geometry must be a no-op");
        CHECK(quiet.BirthEmptyLevel(kL0, 11, 9) == Birth::kResized,
              "quiet map must take the exclusive resize");
        auto after = quiet.GetLevelLayout();
        CHECK(after[kL0].cfg.bitSpacePower == 11 && after[kL0].cfg.lookaheadBits == 9,
              "exclusive resize did not publish requested geometry");
        CHECK(after[kBottomLevel].baseSlot == (1ull << 11),
              "exclusive resize must rebase the later level");
        CHECK(quiet.BirthEmptyLevel(kL0, 11, 9) == Birth::kAlreadyThere,
              "resized geometry must read back as already-there");
        // Undersized recycled slot on a quiet map: exclusive path widens it.
        CHECK(quiet.BirthEmptyLevel(kL0, 13, 7) == Birth::kResized,
              "quiet map must widen an undersized slot");
        after = quiet.GetLevelLayout();
        CHECK(after[kL0].cfg.bitSpacePower == 13 &&
                  after[kBottomLevel].baseSlot == (1ull << 13),
              "widening resize did not publish");
        CHECK(quiet.BirthEmptyLevel(kL0, 0, 9) == Birth::kInvalid &&
                  quiet.BirthEmptyLevel(7, 11, 9) == Birth::kInvalid,
              "invalid geometry/level must be rejected");
    }

    // ---- Part B: lazy migration in flight on the later level ------------
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{l0, bottom});
    map.SetInsertDeltaCap(0);

    std::vector<uint64_t> hashes;
    hashes.reserve(kRoutes);
    std::mt19937_64 rng(0x4249525448ULL);
    for (size_t i = 0; i < kRoutes; ++i) hashes.push_back(rng());
    map.PutHashBatch(hashes.data(), hashes.size(), kBottom, std::string());
    CHECK(map.EnsureLevelCapacityForRegeneration(kBottomLevel, hashes.size()),
          "could not begin lazy bottom widen");
    const auto pending = map.GetLevelLayout();
    CHECK(pending.size() == 2 && pending[kBottomLevel].cfg.bitSpacePower == 15,
          "lazy successor geometry not visible");
    CHECK(map.GetMemoryBreakdown().migrating &&
              map.GetMemoryBreakdown().staging_entries == 0,
          "lazy widen must be in flight without copied routes");
    const uint64_t bottom_base = pending[kBottomLevel].baseSlot;
    CHECK(bottom_base == (1ull << 12), "unexpected bottom base");

    // The old API documents the dependency: moving the bottom's base is
    // refused while its migration is live.
    CHECK(!map.ResizeEmptyLevel(kL0, 11, 10),
          "ResizeEmptyLevel must refuse a base-moving resize during migration");
    // An undersized recycled slot cannot bypass the migration either.
    CHECK(map.BirthEmptyLevel(kL0, 13, 8) == Birth::kMigrationBase,
          "undersized slot must report the migration conflict, not settle");
    // Encoding-only birth: K 21 requested as (11, 10); slot count kept.
    CHECK(map.BirthEmptyLevel(kL0, 11, 10) == Birth::kEncodingOnly,
          "birth during migration must settle encoding-only");
    auto lay = map.GetLevelLayout();
    CHECK(lay[kL0].cfg.bitSpacePower == 12 && lay[kL0].cfg.lookaheadBits == 9,
          "encoding-only birth must keep bsp and set la for K");
    CHECK(lay[kBottomLevel].baseSlot == bottom_base &&
              lay[kBottomLevel].cfg.bitSpacePower == 15,
          "encoding-only birth must not move or revert the migrating level");
    CHECK(map.GetMemoryBreakdown().migrating &&
              map.ValueWidthRefreshActive(kBottom),
          "encoding-only birth must not disturb the migration epoch");
    CHECK(map.BirthEmptyLevel(kL0, 11, 10) == Birth::kAlreadyThere &&
              map.BirthEmptyLevel(kL0, 12, 9) == Birth::kAlreadyThere,
          "same K under either split must be a no-op");

    // A route sweep holding the shared freeze on top of the migration: the
    // birth must still settle on this thread, promptly.
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        CHECK(!map.ResizeEmptyLevel(kL0, 11, 11),
              "ResizeEmptyLevel must refuse while the freeze is held shared");
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(map.BirthEmptyLevel(kL0, 11, 11) == Birth::kEncodingOnly,
              "birth under a held shared freeze must settle encoding-only");
        const auto waited = std::chrono::steady_clock::now() - t0;
        CHECK(waited < std::chrono::seconds(1),
              "birth under a held shared freeze must not wait");
        lay = map.GetLevelLayout();
        CHECK(lay[kL0].cfg.bitSpacePower == 12 && lay[kL0].cfg.lookaheadBits == 10,
              "held-freeze birth did not publish K = 22 encoding");
        CHECK(map.BirthEmptyLevel(kL0, 12, 10) == Birth::kAlreadyThere,
              "no-op birth under a held freeze must not block");
    }

    // Deterministic concurrency: a sweeper keeps re-acquiring the shared
    // freeze while births alternate between two contracts. Every birth must
    // settle without the exclusive freeze; kResized is impossible while the
    // bottom migration is live.
    {
        std::atomic<bool> stop{false};
        std::thread sweeper([&] {
            while (!stop.load(std::memory_order_acquire)) {
                auto freeze = map.AcquireSweepWidthFreeze();
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        });
        const auto t0 = std::chrono::steady_clock::now();
        size_t encoding_only = 0;
        for (int i = 0; i < 200; ++i) {
            const uint8_t la = (i & 1) ? 12 : 11;   // K 23 / K 22
            const Birth r = map.BirthEmptyLevel(kL0, 11, la);
            if (r == Birth::kEncodingOnly) ++encoding_only;
            if (r != Birth::kEncodingOnly && r != Birth::kAlreadyThere) {
                stop.store(true, std::memory_order_release);
                sweeper.join();
                std::cerr << "FAIL: concurrent birth outcome "
                          << axiom::TRLMap::EmptyLevelBirthName(r) << '\n';
                return 1;
            }
        }
        stop.store(true, std::memory_order_release);
        sweeper.join();
        const auto waited = std::chrono::steady_clock::now() - t0;
        CHECK(encoding_only >= 199, "alternating contracts must each republish");
        CHECK(waited < std::chrono::seconds(5),
              "200 births under a live sweeper took too long");
        CHECK(map.GetMemoryBreakdown().migrating, "migration must still be live");
    }
    // The last sweeper-loop birth requested K 23 as (11, 12): kept bsp 12, la 11.
    lay = map.GetLevelLayout();
    CHECK(lay[kL0].cfg.bitSpacePower == 12 && lay[kL0].cfg.lookaheadBits == 11,
          "sweeper-loop births must leave the K 23 encoding");
    const uint8_t independent_la = lay[kL0].cfg.lookaheadBits;

    // Routes written under the encoding-only geometry are readable and
    // close the level for further births.
    std::vector<uint64_t> l0_hashes;
    l0_hashes.reserve(5000);
    for (size_t i = 0; i < 5000; ++i) l0_hashes.push_back(rng());
    map.PutHashBatch(l0_hashes.data(), l0_hashes.size(), kL0Value, std::string());
    CHECK(map.GetLevelPackedEntryCount(kL0) == l0_hashes.size(),
          "L0 routes not packed under the encoding-only geometry");
    for (uint64_t hash : l0_hashes) {
        CHECK(HasValue(map.GetByHash(hash), kL0Value),
              "L0 route missing under encoding-only geometry");
    }
    CHECK(map.BirthEmptyLevel(kL0, 11, 9) == Birth::kNotEmpty,
          "populated level must answer not-empty");
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        CHECK(map.BirthEmptyLevel(kL0, 11, 9) == Birth::kNotEmpty,
              "populated level must answer not-empty under a held freeze");
    }

    // Complete the bottom migration the way compaction does and verify the
    // independent birth survives completion and conservation holds.
    std::sort(hashes.begin(), hashes.end());
    {
        std::vector<uint8_t> provenance(hashes.size(), 1);
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data(), provenance.data(), hashes.size(), 1, kBottom,
            std::vector<uint16_t>{kBottom});
        CHECK(stats.source_routes == hashes.size() &&
                  stats.reused_routes == hashes.size() &&
                  stats.refreshed_routes == hashes.size() &&
                  stats.inserted_routes == 0 && stats.removed_routes == 0,
              "unexpected lazy relocation accounting");
    }
    for (uint64_t hash : hashes) {
        CHECK(HasValue(map.GetByHash(hash), kBottom),
              "bottom route missing after relocation");
    }
    map.FinishValueWidthRefresh(kBottom);
    const auto settled = map.GetMemoryBreakdown();
    lay = map.GetLevelLayout();
    CHECK(!settled.migrating && settled.staging_entries == 0 &&
              !map.ValueWidthRefreshActive(kBottom),
          "lazy widen did not settle");
    CHECK(lay[kL0].cfg.bitSpacePower == 12 &&
              lay[kL0].cfg.lookaheadBits == independent_la,
          "completion must adopt the independent encoding-only birth");
    CHECK(lay[kBottomLevel].cfg.bitSpacePower == 15 &&
              lay[kBottomLevel].baseSlot == lay[kL0].slotCount,
          "completion must rebase consistently");
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        CHECK(map.CountPackedEntriesForValuesWidthFrozen({kBottom}) == kRoutes,
              "bottom route conservation failed");
        CHECK(map.CountPackedEntriesForValuesWidthFrozen({kL0Value}) ==
                  l0_hashes.size(),
              "L0 route conservation failed");
    }
    for (uint64_t hash : hashes) {
        CHECK(HasValue(map.GetByHash(hash), kBottom),
              "bottom route missing after completion");
    }
    for (uint64_t hash : l0_hashes) {
        CHECK(HasValue(map.GetByHash(hash), kL0Value),
              "L0 route missing after completion");
    }
    // Negative probes against the reborn level must stay near n / 2^K.
    {
        size_t false_candidates = 0;
        constexpr size_t kProbes = 200000;
        for (size_t i = 0; i < kProbes; ++i) {
            if (HasValue(map.GetByHash(rng()), kL0Value)) ++false_candidates;
        }
        CHECK(false_candidates < kProbes / 50,
              "negative candidate rate on reborn level too high: "
                  << false_candidates);
    }
    std::cout << "trl_empty_level_birth: OK\n";
    return 0;
}
