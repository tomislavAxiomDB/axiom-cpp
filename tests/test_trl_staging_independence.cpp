// A compaction-owned lazy migration owns only its modified level.
//
// Production failure (2026-09-30, 1B screen, C2 paced): an optional tier-3
// fold held the bottom level's active-incoming migration for its whole
// 1099 s body. Every L0 -> tier-1 claim was rolled back, first because the
// empty tier-1 birth (a shrink) would move the migrating level's base, then
// because PrepareLevelForActiveIncoming deferred ANY destination while any
// migration was published. L0 reached its 32-run cap and writes stopped.
//
// This gate holds a real owned migration on the LAST level and proves:
//   * an earlier empty recycled level is born encoding-only without blocking
//     (non-blocking birth, no base move), while the old resize still refuses;
//   * an earlier populated level with enough capacity is READY with no
//     migration of its own, and the published owner is unchanged;
//   * the same level needing growth, and the migrating level itself, still
//     defer without publishing anything (one staging namespace);
//   * routes written into both levels during the migration are readable, and
//     after release/settle the owner clears and every route is conserved.
#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

namespace {

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "FAIL line " << __LINE__ << ": " << msg << '\n';     \
            return 1;                                                         \
        }                                                                     \
    } while (0)

bool Has(axiom::TRLMap& map, uint64_t hash, uint16_t value) {
    const auto found = map.GetByHash(hash);
    return std::find(found.begin(), found.end(), value) != found.end();
}

axiom::TRLMap::LevelConfig Level(uint32_t bsp, uint32_t k, uint16_t lo) {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = static_cast<uint8_t>(bsp);
    cfg.lookaheadBits = static_cast<uint8_t>(k - bsp);
    cfg.valueBits = 1;
    cfg.valueMin = lo;
    cfg.valueMax = static_cast<uint16_t>(lo + 1);
    return cfg;
}

}  // namespace

int main() {
    using Result = axiom::TRLMap::RegenerationCapacityResult;
    using Birth = axiom::TRLMap::EmptyLevelBirth;
    constexpr uint32_t kTarget = 37;
    constexpr size_t kCount = 2048;
    constexpr uint32_t kEmpty = 0, kTier = 1, kBottom = 2;
    constexpr uint16_t kTierResident = 2, kTierFresh = 3;
    constexpr uint16_t kBottomResident = 4, kBottomFresh = 5;
    const uint32_t fit = axiom::TRLMap::MemoryOptimalBitSpacePower(2 * kCount, kTarget);

    // Empty recycled slot one bit OVERSIZED (a drained tier keeps its last
    // fill's geometry); populated tier sized for 2*kCount; bottom one bit
    // short so its incoming preparation must publish an owned lazy widen.
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Level(fit + 1, kTarget, 0), Level(fit, kTarget, kTierResident),
        Level(fit - 1, kTarget, kBottomResident)});
    map.SetInsertDeltaCap(0);
    std::mt19937_64 random(0x5354414745ULL);
    auto hashes = [&](size_t n) {
        std::vector<uint64_t> out(n);
        for (auto& hash : out) hash = random();
        std::sort(out.begin(), out.end());
        return out;
    };
    auto tier_resident = hashes(kCount), tier_incoming = hashes(kCount);
    auto bottom_resident = hashes(kCount), bottom_incoming = hashes(kCount);
    map.NotifyBucketCreated(kTierResident);
    map.PutHashBatch(tier_resident.data(), tier_resident.size(), kTierResident, "");
    map.NotifyBucketCreated(kBottomResident);
    map.PutHashBatch(bottom_resident.data(), bottom_resident.size(), kBottomResident, "");
    CHECK(map.StagingMigrationOwner() == 0, "owner published on a quiet map");

    // The bottom merge claims its destination and publishes its owned widen.
    map.MarkMergeTransition({kBottom}, {kBottom});
    map.NotifyBucketCreated(kBottomFresh);
    uint64_t hold = 0;
    CHECK(map.PrepareLevelForActiveIncoming(kBottom, 2 * kCount, kTarget, &hold,
                                            kBottomFresh) == Result::kReady &&
              hold != 0,
          "bottom growth did not publish an owned migration");
    CHECK(map.StagingMigrationOwner() == hold && map.GetMemoryBreakdown().migrating,
          "published owner does not name the bottom claim");
    const auto pending = map.GetLevelLayout();
    const uint64_t bottom_base = pending[kBottom].baseSlot;

    // Empty recycled level before the migrating one, born for the next
    // contract K+1 at its memory-optimal (smaller) split: a shrink would move
    // the bottom base, so the old resize refuses; the birth settles
    // encoding-only on this thread without waiting on any freeze.
    CHECK(!map.ResizeEmptyLevel(kEmpty, static_cast<uint8_t>(fit),
                                static_cast<uint8_t>(kTarget + 1 - fit)),
          "old resize must refuse a base-moving shrink during the migration");
    {
        auto sweep = map.AcquireSweepWidthFreeze();
        const Birth birth = map.BirthEmptyLevel(kEmpty, static_cast<uint8_t>(fit),
                                                static_cast<uint8_t>(kTarget + 1 - fit),
                                                /*wait_for_shared_freeze=*/false);
        CHECK(birth == Birth::kEncodingOnly,
              "non-blocking birth did not settle encoding-only: "
                  << axiom::TRLMap::EmptyLevelBirthName(birth));
        // The same contract is now a no-op, under either split.
        CHECK(map.BirthEmptyLevel(kEmpty, static_cast<uint8_t>(fit),
                                  static_cast<uint8_t>(kTarget + 1 - fit), false) ==
                  Birth::kAlreadyThere,
              "repeated birth must be already-there");
    }
    auto lay = map.GetLevelLayout();
    CHECK(lay[kEmpty].cfg.bitSpacePower == fit + 1 &&
              lay[kEmpty].cfg.bitSpacePower + lay[kEmpty].cfg.lookaheadBits == kTarget + 1 &&
              lay[kBottom].baseSlot == bottom_base &&
              map.StagingMigrationOwner() == hold,
          "encoding-only birth moved a base or disturbed the owned migration");

    // Populated earlier level with enough capacity: independent of the
    // bottom's migration. READY, publishes nothing, owner unchanged.
    map.MarkMergeTransition({kTier}, {kTier});
    map.NotifyBucketCreated(kTierFresh);
    uint64_t tier_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, 2 * kCount, kTarget, &tier_hold,
                                            kTierFresh) == Result::kReady &&
              tier_hold == 0,
          "capacity-sufficient level deferred behind another level's migration");
    CHECK(map.StagingMigrationOwner() == hold &&
              map.GetValueWidth(kTierFresh) + fit == kTarget,
          "independent preparation changed the owner or the fresh width");
    // The same level needing growth still needs the one staging namespace.
    uint64_t grow_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, 64 * kCount, kTarget, &grow_hold,
                                            kTierFresh) == Result::kDeferred &&
              grow_hold == 0 && map.GetLevelLayout()[kTier].cfg.bitSpacePower == fit &&
              map.StagingMigrationOwner() == hold,
          "growth behind a foreign migration must defer without publishing");
    // The migrating level itself remains owned.
    uint64_t own_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kBottom, 2 * kCount, kTarget, &own_hold,
                                            kBottomFresh) == Result::kDeferred &&
              own_hold == 0,
          "second preparation of the migrating level must defer");

    // Both merges publish their incoming runs while the migration is live.
    for (size_t begin = 0; begin < kCount; begin += 128) {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(tier_incoming.data() + begin, nullptr,
            128, 128, kTierFresh, false, nullptr);
        map.PutPublishedHashBatchWidthFrozen(bottom_incoming.data() + begin, nullptr,
            128, 128, kBottomFresh, false, nullptr);
    }
    for (uint64_t hash : tier_incoming)
        CHECK(Has(map, hash, kTierFresh), "tier route missing during migration");
    for (uint64_t hash : bottom_incoming)
        CHECK(Has(map, hash, kBottomFresh), "bottom route missing during migration");
    map.UnmarkMergeTransition({kTier}, {kTier});

    CHECK(map.ReleaseActiveIncomingMigration(kBottom, hold), "owned release failed");
    map.UnmarkMergeTransition({kBottom}, {kBottom});
    CHECK(map.SettleReleasedMigrationForSource(kBottom), "released migration did not settle");
    const auto settled = map.GetMemoryBreakdown();
    CHECK(!settled.migrating && settled.staging_entries == 0 &&
              settled.duplicate_entries == 0 && map.StagingMigrationOwner() == 0,
          "migration did not settle or owner did not clear");
    lay = map.GetLevelLayout();
    CHECK(lay[kEmpty].cfg.bitSpacePower == fit + 1 && lay[kTier].cfg.bitSpacePower == fit &&
              lay[kBottom].cfg.bitSpacePower >= fit &&
              lay[kBottom].baseSlot == lay[kEmpty].slotCount + lay[kTier].slotCount,
          "completion did not adopt the independent levels or rebase consistently");
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        CHECK(map.CountPackedEntriesForValuesWidthFrozen({kTierResident}) == kCount &&
                  map.CountPackedEntriesForValuesWidthFrozen({kTierFresh}) == kCount &&
                  map.CountPackedEntriesForValuesWidthFrozen({kBottomResident}) == kCount &&
                  map.CountPackedEntriesForValuesWidthFrozen({kBottomFresh}) == kCount,
              "route conservation failed");
    }
    for (const auto* set : {&tier_resident, &tier_incoming})
        for (uint64_t hash : *set)
            CHECK(Has(map, hash, set == &tier_resident ? kTierResident : kTierFresh),
                  "tier route missing after completion");
    for (const auto* set : {&bottom_resident, &bottom_incoming})
        for (uint64_t hash : *set)
            CHECK(Has(map, hash, set == &bottom_resident ? kBottomResident : kBottomFresh),
                  "bottom route missing after completion");
    std::cout << "trl_staging_independence: empty birth, ready independent level, "
                 "deferred growth/own level, conservation OK\n";
    return 0;
}
