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
//   * an earlier empty recycled level can move unrelated logical bases, and
//     non-blocking birth still works while a shared sweep freeze is held;
//   * an earlier populated level with enough capacity is READY with no
//     migration of its own, and the published owner is unchanged;
//   * earlier growth publishes its own migration; only the same level defers;
//   * routes written into both levels during the migration are readable, and
//     either settlement order preserves the other owner's epoch and routes.
#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <utility>
#include <vector>

namespace axiom {

struct TRLMapDisjointMigrationTestAccess {
    static void RestoreEmptyLayout(TRLMap& map,
                                   const std::vector<TRLMap::LevelConfig>& configs) {
        // The durable layout-log constructor takes this recovery path: a
        // settled runtime layout may legitimately contain different K values.
        // No readers or routes exist in this freshly constructed fixture.
        map.RebuildFromLevelConfigs(configs, /*enforce_uniform_k=*/false);
    }
};

}  // namespace axiom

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

int Check(bool bottom_first) {
    using Result = axiom::TRLMap::RegenerationCapacityResult;
    using Birth = axiom::TRLMap::EmptyLevelBirth;
    constexpr uint32_t kTarget = 37;
    constexpr size_t kCount = 2048;
    constexpr uint32_t kEmpty = 0, kTier = 1, kBottom = 2;
    constexpr uint16_t kTierResident = 2, kTierFresh = 3;
    constexpr uint16_t kBottomResident = 4, kBottomFresh = 5;
    const uint32_t fit = axiom::TRLMap::MemoryOptimalBitSpacePower(2 * kCount, kTarget);

    // Both populated levels need growth for their incoming populations.
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Level(fit + 1, kTarget, 0), Level(fit - 1, kTarget, kTierResident),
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

    // Logical bases may change while physical parent authority remains held.
    CHECK(map.ResizeEmptyLevel(kEmpty, static_cast<uint8_t>(fit),
                                static_cast<uint8_t>(kTarget + 1 - fit)),
          "independent base-moving shrink refused during a foreign migration");
    CHECK(map.GetLevelLayout()[kBottom].baseSlot != bottom_base &&
              map.StagingMigrationOwner(kBottom) == hold,
          "base-moving shrink did not preserve the exact bottom owner");
    const uint64_t rebased_bottom = map.GetLevelLayout()[kBottom].baseSlot;
    {
        auto sweep = map.AcquireSweepWidthFreeze();
        const Birth birth = map.BirthEmptyLevel(kEmpty, static_cast<uint8_t>(fit - 1),
                                                static_cast<uint8_t>(kTarget + 2 - (fit - 1)),
                                                /*wait_for_shared_freeze=*/false);
        CHECK(birth == Birth::kEncodingOnly,
              "non-blocking birth did not settle encoding-only: "
                  << axiom::TRLMap::EmptyLevelBirthName(birth));
        // The same contract is now a no-op, under either split.
        CHECK(map.BirthEmptyLevel(kEmpty, static_cast<uint8_t>(fit - 1),
                                  static_cast<uint8_t>(kTarget + 2 - (fit - 1)), false) ==
                  Birth::kAlreadyThere,
              "repeated birth must be already-there");
    }
    auto lay = map.GetLevelLayout();
    CHECK(lay[kEmpty].cfg.bitSpacePower == fit &&
              lay[kEmpty].cfg.bitSpacePower + lay[kEmpty].cfg.lookaheadBits == kTarget + 2 &&
              lay[kBottom].baseSlot == rebased_bottom &&
              map.StagingMigrationOwner(kBottom) == hold,
          "encoding-only birth moved a base or disturbed the owned migration");

    // Populated earlier level with enough capacity: independent of the
    // bottom's migration. READY, publishes nothing, owner unchanged.
    map.MarkMergeTransition({kTier}, {kTier});
    map.NotifyBucketCreated(kTierFresh);
    uint64_t tier_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, kCount, kTarget, &tier_hold,
                                            kTierFresh) == Result::kReady &&
              tier_hold == 0,
          "capacity-sufficient level deferred behind another level's migration");
    CHECK(map.StagingMigrationOwner() == hold &&
              map.GetValueWidth(kTierFresh) + fit - 1 == kTarget,
          "independent preparation changed the owner or the fresh width");
    // Growth has independent ownership even though the older bottom remains
    // held. This is the production dependency the old global slot prevented.
    uint64_t grow_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, 2 * kCount, kTarget, &grow_hold,
                                            kTierFresh) == Result::kReady &&
              grow_hold != 0 && grow_hold != hold &&
              map.GetLevelLayout()[kTier].cfg.bitSpacePower == fit &&
              map.StagingMigrationOwner(kTier) == grow_hold &&
              map.StagingMigrationOwner(kBottom) == hold,
          "growth behind a foreign migration did not publish independently");
    // The migrating level itself remains owned.
    uint64_t own_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kBottom, 2 * kCount, kTarget, &own_hold,
                                            kBottomFresh) == Result::kDeferred &&
              own_hold == 0,
          "second preparation of the migrating level must defer");
    own_hold = 123;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, 2 * kCount, kTarget, &own_hold,
                                            kTierFresh) == Result::kDeferred && own_hold == 0,
          "second preparation of the shallow level must defer");
    CHECK(!map.ReleaseActiveIncomingMigration(kBottom, grow_hold) &&
              !map.ReleaseActiveIncomingMigration(kTier, hold),
          "a foreign owner token released the wrong level");
    CHECK(map.AddLevel(Level(fit, kTarget, 6)),
          "unrelated appended level was blocked by active migrations");
    map.SetValueReadSuppressed(6, true);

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
    const uint32_t first = bottom_first ? kBottom : kTier;
    const uint32_t second = bottom_first ? kTier : kBottom;
    const uint64_t first_hold = bottom_first ? hold : grow_hold;
    const uint64_t second_hold = bottom_first ? grow_hold : hold;
    CHECK(map.ReleaseActiveIncomingMigration(first, first_hold), "first owned release failed");
    map.UnmarkMergeTransition({first}, {first});
    CHECK(map.SettleReleasedMigrationForSource(first), "first released migration did not settle");
    CHECK(map.StagingMigrationOwner(first) == 0 &&
              map.StagingMigrationOwner(second) == second_hold &&
              !map.SettleReleasedMigrationForSource(second),
          "first settlement cleared or drained the still-held peer");
    for (uint64_t hash : tier_incoming)
        CHECK(Has(map, hash, kTierFresh), "tier route missing between settlements");
    for (uint64_t hash : bottom_incoming)
        CHECK(Has(map, hash, kBottomFresh), "bottom route missing between settlements");
    CHECK(map.ReleaseActiveIncomingMigration(second, second_hold), "second owned release failed");
    map.UnmarkMergeTransition({second}, {second});
    CHECK(map.SettleReleasedMigrationForSource(second), "second released migration did not settle");
    const auto settled = map.GetMemoryBreakdown();
    CHECK(!settled.migrating && settled.staging_entries == 0 &&
              settled.duplicate_entries == 0 && map.StagingMigrationOwner() == 0,
          "migration did not settle or owner did not clear");
    lay = map.GetLevelLayout();
    CHECK(lay.size() == 4 && lay[kEmpty].cfg.bitSpacePower == fit &&
              lay[kTier].cfg.bitSpacePower == fit &&
              lay[kBottom].cfg.bitSpacePower >= fit &&
              lay[kBottom].baseSlot == lay[kEmpty].slotCount + lay[kTier].slotCount &&
              (lay[3].cfg.read_suppressed_values & 1u) != 0,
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
    // Reusing a physical level must mint a new epoch; cleanup with an old
    // token cannot release this later compaction's migration.
    map.MarkMergeTransition({kTier}, {kTier});
    uint64_t next_hold = 0;
    CHECK(map.PrepareLevelForActiveIncoming(kTier, 8 * kCount, kTarget, &next_hold) == Result::kReady &&
              next_hold > std::max(hold, grow_hold),
          "same-level reincarnation did not mint a new owner epoch");
    CHECK(!map.ReleaseActiveIncomingMigration(kTier, grow_hold) &&
              map.StagingMigrationOwner(kTier) == next_hold &&
              !map.SettleReleasedMigrationForSource(kTier),
          "stale cleanup released a new incarnation");
    CHECK(map.ReleaseActiveIncomingMigration(kTier, next_hold), "new owner release failed");
    map.UnmarkMergeTransition({kTier}, {kTier});
    CHECK(map.SettleReleasedMigrationForSource(kTier), "new owner did not settle");

    // Capture/restore the settled representation, including the re-based
    // physical levels. Recovery must preserve genuine resident precision.
    lay = map.GetLevelLayout();
    std::vector<axiom::TRLMap::LevelConfig> configs;
    for (const auto& level : lay) configs.push_back(level.cfg);
    auto seed_configs = configs;
    for (auto& config : seed_configs)
        config.lookaheadBits = static_cast<uint8_t>(kTarget - config.bitSpacePower);
    axiom::TRLMap restored(seed_configs);
    axiom::TRLMapDisjointMigrationTestAccess::RestoreEmptyLayout(restored, configs);
    restored.SetInsertDeltaCap(0);
    const auto restored_layout = restored.GetLevelLayout();
    CHECK(restored_layout.size() == lay.size(), "recovered level count differs");
    for (size_t i = 0; i < lay.size(); ++i)
        CHECK(restored_layout[i].cfg.bitSpacePower == lay[i].cfg.bitSpacePower &&
                  restored_layout[i].cfg.lookaheadBits == lay[i].cfg.lookaheadBits &&
                  restored_layout[i].baseSlot == lay[i].baseSlot &&
                  restored_layout[i].baseChunk == lay[i].baseChunk &&
                  restored_layout[i].bitsPerEntry == lay[i].bitsPerEntry,
              "recovery did not restore the exact heterogeneous geometry");
    for (const auto& level : lay) {
        for (uint16_t value = level.cfg.valueMin; value <= level.cfg.valueMax; ++value) {
            restored.NotifyBucketCreatedCapped(value,
                level.cfg.bitSpacePower + map.GetValueWidth(value), false);
            CHECK(restored.GetValueWidth(value) == map.GetValueWidth(value),
                  "recovery changed genuine resident precision");
        }
        for (uint64_t local = 0; local < level.chunkCount; ++local) {
            const uint64_t chunk = level.baseChunk + local;
            std::vector<uint8_t> bytes(map.GetSerializedChunkSize(chunk));
            if (bytes.empty()) continue;
            CHECK(map.SerializeChunk(chunk, bytes.data(), bytes.size()) == bytes.size() &&
                      restored.DeserializeChunk(chunk, bytes.data(), bytes.size()),
                  "settled route checkpoint did not roundtrip");
        }
    }
    {
        auto freeze = restored.AcquireSweepWidthFreeze();
        for (uint16_t value : {kTierResident, kTierFresh, kBottomResident, kBottomFresh})
            CHECK(restored.CountPackedEntriesForValuesWidthFrozen({value}) == kCount,
                  "checkpoint recovery changed route multiplicity");
    }
    for (const auto& [hashes, value] : {
             std::pair{&tier_resident, kTierResident}, std::pair{&tier_incoming, kTierFresh},
             std::pair{&bottom_resident, kBottomResident}, std::pair{&bottom_incoming, kBottomFresh}})
        for (uint64_t hash : *hashes)
            CHECK(Has(map, hash, value) && Has(restored, hash, value),
                  "route missing after epoch reuse or checkpoint restore");
    CHECK(!map.GetMemoryBreakdown().migrating &&
              map.GetMemoryBreakdown().lazy_widen_drain_peak_bytes <=
                  map.GetMemoryBreakdown().lazy_widen_drain_limit_bytes,
          "final migration exceeded its transient allowance");
    std::cout << "trl_staging_independence: " << (bottom_first ? "bottom" : "shallow")
              << " first, disjoint growth, rebasing, epochs and recovery OK\n";
    return 0;
}

int main() {
    if (Check(false) != 0) return 1;
    return Check(true);
}
