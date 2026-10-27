// Deterministic mutation-provenance regression. Source-only expansion of the
// separately preserved minimal stable-refresh-discard-alias reproducer.
// No persistent files, database instance, randomized search or test hook.
#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr uint32_t kBsp = 14;
constexpr uint8_t kFull = 7;
constexpr uint16_t kStable = 1;
constexpr uint16_t kForeign = 2;

void Require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
uint64_t Hash(uint32_t slot, uint32_t lookahead, uint64_t salt) {
    Require(slot < (1u << kBsp) && lookahead < (1u << kFull) &&
                salt < (uint64_t{1} << (64 - kBsp - kFull)),
            "declared independent hash fields overlap");
    return (uint64_t{slot} << (64 - kBsp)) |
           (uint64_t{lookahead} << (64 - kBsp - kFull)) | salt;
}
bool Present(axiom::TRLMap& map, uint64_t hash, uint16_t value = kStable) {
    const auto values = map.GetByHash(hash);
    return std::find(values.begin(), values.end(), value) != values.end();
}
uint64_t Count(axiom::TRLMap& map, uint16_t value) {
    auto freeze = map.AcquireSweepWidthFreeze();
    return map.CountPackedEntriesForValuesWidthFrozen({value});
}

// Query the existing public API so this same test also compiles against the
// unmodified baseline. The range check keeps the assertion level-specific.
bool RefreshesLevelValue(axiom::TRLMap& map, size_t level, uint16_t value) {
    const auto layout = map.GetLevelLayout();
    const auto& cfg = layout.at(level).cfg;
    return value >= cfg.valueMin && value <= cfg.valueMax &&
           map.ValueWidthRefreshActive(value);
}

struct Geometry {
    const char* name;
    uint8_t value_bits;
    std::vector<uint16_t> inputs;
    size_t primary;
    size_t duplicate;
    size_t foreign;
    bool byte_projection;
    size_t mask_bytes;
};
std::vector<Geometry> Geometries() {
    // One-byte provenance alone does NOT select the byte projection: the
    // physical value range must also contain at most eight values.
    return {
        {"byte", 3, {kStable, kStable, kForeign}, 1, 0, 2, true, 1},
        {"wide-values", 4, {kStable, kStable, kForeign}, 1, 0, 2, false, 1},
        // Stable primary is bit8 and discard is bit9, in the second byte.
        // Stable bit0 models a second physical fragment with the same value.
        {"wide-mask", 4, {kStable, kForeign, 3, 4, 5, 6, 7, 8, kStable},
         8, 0, 1, false, 2}
    };
}

struct Record {
    uint64_t hash;
    std::vector<size_t> contributors;
    bool discard;
};
void Publish(axiom::TRLMap& map, const Geometry& geometry,
             const std::vector<Record>& records, bool epoch,
             uint16_t output_value = kStable) {
    Require(!records.empty(), "empty frontier");
    const size_t bytes = (geometry.inputs.size() + 1u + 7u) / 8u;
    Require(bytes == geometry.mask_bytes, "provenance geometry changed");
    std::vector<uint64_t> hashes;
    std::vector<uint8_t> masks(records.size() * bytes, 0);
    uint64_t source_count = 0, discarded = 0, reused = 0, inserted = 0;
    for (size_t i = 0; i < records.size(); ++i) {
        const auto& record = records[i];
        hashes.push_back(record.hash);
        bool output_contributed = false;
        for (size_t position : record.contributors) {
            Require(position < geometry.inputs.size(), "source position outside mask");
            const uint8_t bit = static_cast<uint8_t>(1u << (position % 8u));
            auto& byte = masks[i * bytes + position / 8u];
            Require((byte & bit) == 0, "duplicate source position in model");
            byte |= bit;
            ++source_count;
            output_contributed |= geometry.inputs[position] == output_value;
        }
        if (record.discard) {
            ++discarded;
            masks[i * bytes + geometry.inputs.size() / 8u] |=
                static_cast<uint8_t>(1u << (geometry.inputs.size() % 8u));
        } else if (output_contributed) {
            ++reused;
        } else {
            ++inserted;
        }
    }
    axiom::TRLMap::PublishedRelocationStats stats;
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data(), masks.data(), hashes.size(), bytes, output_value,
            geometry.inputs, -1, true, 0, true);
    }
    // Expected counts come from the explicit physical contributors above,
    // including repeated IDs. They do not use lookup results or packed bytes.
    Require(stats.source_routes == source_count &&
                stats.discarded_records == discarded &&
                stats.reused_routes == reused &&
                stats.inserted_routes == inserted &&
                stats.removed_routes == source_count - reused &&
                stats.refreshed_routes == (epoch ? reused : 0u) &&
                stats.deferred_routes == 0,
            "frontier changed physical contributor accounting");
    const bool fused = epoch && reused != 0;
    Require(stats.fused_routes == (fused ? records.size() : 0u),
            "unexpected stable destination mutation kernel");
    if (fused)
        Require(stats.fused_locks.acquisitions != 0,
                "fused frontier did not mutate its destination chunk");
    else if (source_count != reused)
        Require(stats.remove_locks.acquisitions != 0,
                "discard frontier did not execute ordinary provenance mutation");
}

enum class Shape { Control, FullSuffix, LowRemainder, Multiplicity, ZeroWidth, NoEpoch };
const char* Name(Shape shape) {
    switch (shape) {
        case Shape::Control: return "control";
        case Shape::FullSuffix: return "full-suffix";
        case Shape::LowRemainder: return "low-remainder";
        case Shape::Multiplicity: return "multiplicity";
        case Shape::ZeroWidth: return "zero-width";
        case Shape::NoEpoch: return "no-epoch";
    }
    throw std::runtime_error("unknown case shape");
}

void Run(const Geometry& geometry, bool mixed, Shape shape) {
    const bool epoch = shape != Shape::NoEpoch;
    const bool multiple = shape == Shape::Multiplicity || shape == Shape::ZeroWidth;
    const uint8_t old_width = !epoch ? kFull : shape == Shape::ZeroWidth ? 0 : 4;
    axiom::TRLMap map(uint64_t{1} << kBsp, kFull, geometry.value_bits, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(kStable, kBsp + old_width, false);
    map.NotifyBucketCreated(kForeign);
    const auto layout = map.GetLevelLayout();
    Require(layout.size() == 1 && layout[0].cfg.bitSpacePower == kBsp &&
                layout[0].cfg.lookaheadBits == kFull &&
                layout[0].cfg.valueBits == geometry.value_bits &&
                layout[0].cfg.valueMin == 0 &&
                layout[0].cfg.valueMax == (1u << geometry.value_bits) - 1u &&
                map.GetValueWidth(kStable) == old_width,
            "declared quotient/lookahead/value geometry differs");
    const bool actual_projection = geometry.mask_bytes == 1 &&
        static_cast<uint32_t>(layout[0].cfg.valueMax - layout[0].cfg.valueMin) < 8;
    Require(actual_projection == geometry.byte_projection,
            "fixture does not select its declared projection branch");
    if (geometry.mask_bytes == 2)
        Require(geometry.primary == 8 && geometry.inputs.size() == 9,
                "general mask case must exercise second-byte source/discard bits");

    // Full alias: D's full5 equals R's old40>>3=5, but D's own old class is0.
    // Low alias: D21&15=5 equals R's old class5; D's true old class is2.
    // Multiplicity: D42 twice, R40 and T47 are anonymous old-class5 witnesses.
    // The newcomer has full suffix5 (or0 for zero-width) and must survive
    // consumption of all old witnesses sharing that numeric representation.
    const uint32_t discard_la = multiple ? 42u : shape == Shape::LowRemainder ? 21u : 5u;
    const uint32_t survivor_la = shape == Shape::Control ? 48u : 40u;
    const uint64_t discarded = Hash(19, discard_la, 1);
    const uint64_t survivor = Hash(19, survivor_la, 2);
    const uint64_t later = Hash(19, 47, 3);
    const uint64_t peer = Hash(20, 24, 4);
    const uint64_t newcomer = Hash(19, old_width == 0 ? 0 : 5, 5);
    const uint64_t foreign_guard = Hash(19, 85, 6);

    if (shape == Shape::FullSuffix)
        Require(discard_la == (survivor_la >> 3) && (discard_la >> 3) != (survivor_la >> 3),
                "full-suffix counterexample lost its distinct old classes");
    if (shape == Shape::LowRemainder)
        Require((discard_la & 15u) == (survivor_la >> 3) &&
                    discard_la != (survivor_la >> 3) &&
                    (discard_la >> 3) != (survivor_la >> 3),
                "low-remainder counterexample also matches the full/old prefix");
    std::vector<uint64_t> resident{discarded, survivor};
    if (multiple) { resident.push_back(discarded); resident.push_back(later); }
    if (mixed) resident.push_back(peer);
    const uint64_t initial_stable = resident.size();
    map.PutHashBatch(resident.data(), resident.size(), kStable, std::string());
    std::vector<uint64_t> foreign{discarded, foreign_guard};
    map.PutHashBatch(foreign.data(), foreign.size(), kForeign, std::string());
    Require(Count(map, kStable) == initial_stable && Count(map, kForeign) == 2 &&
                Present(map, discarded) && Present(map, survivor) &&
                (!multiple || Present(map, later)) && (!mixed || Present(map, peer)),
            "initial model or physical multiplicity differs");
    if (epoch) Require(map.BeginValueWidthRefresh(kStable), "could not begin refresh epoch");
    Require(map.ValueWidthRefreshActive(kStable) == epoch,
            "wrong refresh epoch activity");

    uint64_t expected_stable = initial_stable;
    if (multiple) {
        // This is a genuinely new destination witness. No source bit may be
        // fabricated simply because it shares a numeric suffix with old data.
        Publish(map, geometry, {{newcomer, {}, false}}, epoch);
        ++expected_stable;
        Require(Count(map, kStable) == expected_stable, "new full witness count");
    }

    std::vector<size_t> dead_sources{geometry.primary, geometry.foreign};
    if (multiple) dead_sources.push_back(geometry.duplicate);
    std::vector<Record> first{{discarded, dead_sources, true}};
    if (mixed) first.push_back({peer, {geometry.primary}, false});
    Publish(map, geometry, first, epoch);
    expected_stable -= multiple ? 2 : 1;
    Require(Count(map, kStable) == expected_stable && Count(map, kForeign) == 1,
            "discard removed the wrong number of physical source witnesses");
    Require(Present(map, foreign_guard, kForeign) && !Present(map, discarded, kForeign),
            "stable refresh changed an unrelated value's provenance");
    // For zero width, a remaining old0 intentionally matches every query.
    // Counts are useful mid-epoch; exact surviving fingerprints are checked
    // only after all old witnesses have been processed and the epoch closes.
    if (old_width != 0)
        Require(Present(map, survivor) && (!multiple || Present(map, later)),
                "discard consumed a still-unpublished old-prefix class");
    if (mixed) Require(Present(map, peer), "same-frontier retained peer disappeared");

    Publish(map, geometry, {{survivor, {geometry.primary}, false}}, epoch);
    Require(Count(map, kStable) == expected_stable,
            "first later frontier changed physical multiplicity");
    if (multiple) {
        Publish(map, geometry, {{later, {geometry.primary}, false}}, epoch);
        Require(Count(map, kStable) == expected_stable,
                "second same-old-prefix frontier changed multiplicity");
    }
    if (epoch) map.FinishValueWidthRefresh(kStable);
    Require(!map.ValueWidthRefreshActive(kStable) && map.GetValueWidth(kStable) == kFull,
            "final full-width authority differs");
    // Every final lookahead here is distinct. Unlike during the mixed epoch,
    // discarded42 cannot alias newcomer5/0, R40, T47 or the separate-slot peer.
    Require(Count(map, kStable) == expected_stable && Count(map, kForeign) == 1 &&
                Present(map, survivor) && !Present(map, discarded) &&
                (!mixed || Present(map, peer)) &&
                (!multiple || (Present(map, later) && Present(map, newcomer))) &&
                Present(map, foreign_guard, kForeign) && !Present(map, discarded, kForeign),
            "final route population differs from independent surviving fingerprints");
    std::cout << "PASS stable-refresh-provenance geometry=" << geometry.name
              << " mode=" << (mixed ? "mixed" : "discard")
              << " shape=" << Name(shape)
              << " old=" << unsigned(old_width) << " full=" << unsigned(kFull)
              << " stable=" << Count(map, kStable) << " foreign=" << Count(map, kForeign)
              << '\n';
}

// Keep the membership checks separate from the original alias matrix. Three
// calls select the byte projection, general multi-byte removal, and fused
// kernel. Every map has at most seven physical witnesses and 2^14 base slots;
// the one layout-copy case adds only a 2^11-slot empty level. There are no
// per-database allocations, files, workers, or randomized searches here.
void RunMembership(const Geometry& geometry, bool mixed, bool group,
                   bool rebuild = false) {
    constexpr uint8_t old_width = 4;
    constexpr uint16_t uninvolved = 3;
    axiom::TRLMap map(uint64_t{1} << kBsp, kFull, geometry.value_bits, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(kStable, kBsp + old_width, false);
    if (group) map.NotifyBucketCreatedCapped(kForeign, kBsp + old_width, false);
    else map.NotifyBucketCreated(kForeign);
    map.NotifyBucketCreated(uninvolved);

    uint64_t discarded = Hash(19, 5, 1);
    const uint64_t survivor = Hash(19, 48, 2);
    const uint64_t peer = Hash(20, 24, 3);
    // An uninvolved full-width guard0 aliases D5's old prefix0. A genuine
    // group member instead has guard40, whose old prefix5 aliases D's full5.
    // In each case choosing a reader's union of encodings retires the guard.
    uint64_t foreign_guard = Hash(19, group ? 40 : 0, 4);
    uint64_t uninvolved_guard = Hash(22, 83, 5);
    std::vector<uint64_t> stable{discarded, survivor};
    if (mixed) stable.push_back(peer);
    map.PutHashBatch(stable.data(), stable.size(), kStable, std::string());
    // Separate ordinary insertions put the guard before D in its packed run;
    // batching these two full-width entries would hide the wrong-first-match
    // defect on the uninvolved value.
    map.PutHashBatch(&discarded, 1, kForeign, std::string());
    map.PutHashBatch(&foreign_guard, 1, kForeign, std::string());
    map.PutHashBatch(&uninvolved_guard, 1, uninvolved, std::string());
    Require(Count(map, kStable) == stable.size() && Count(map, kForeign) == 2 &&
                Count(map, uninvolved) == 1 && Present(map, survivor) &&
                Present(map, foreign_guard, kForeign),
            "membership fixture's initial source model differs");
    if (group) {
        // A duplicate value is a repeated declaration of membership, not a
        // second physical witness or a different old-width generation.
        Require(map.BeginValueWidthRefreshGroup({kForeign, kStable, kForeign}),
                "could not begin true multi-value refresh group");
    } else {
        Require(map.BeginValueWidthRefresh(kStable), "could not begin singleton refresh");
    }
    auto check_membership = [&] {
        Require(map.ValueWidthRefreshActive(kStable) &&
                    map.ValueWidthRefreshActive(kForeign) == group &&
                    !map.ValueWidthRefreshActive(uninvolved),
                "refresh membership leaked to an uninvolved value");
        Require(map.GetValueWidth(kStable) == kFull &&
                    map.GetValueWidth(kForeign) == kFull,
                "membership publication changed the completed-width registry");
    };
    check_membership();
    map.FinishValueWidthRefresh(uninvolved);
    if (!group) map.FinishValueWidthRefresh(kForeign);
    check_membership();
    if (rebuild) {
        Require(group, "layout-copy case must retain a real group bitmap");
        axiom::TRLMap::LevelConfig appended;
        appended.bitSpacePower = 10;
        appended.lookaheadBits = 11;
        appended.valueBits = 0;
        appended.valueMin = static_cast<uint16_t>(1u << geometry.value_bits);
        appended.valueMax = appended.valueMin;
        Require(map.AddLevel(appended), "ordinary append failed during refresh");
        check_membership();
        Require(map.ResizeEmptyLevel(1, 11, 10),
                "ordinary empty-level config rebuild failed during refresh");
        const auto layout = map.GetLevelLayout();
        Require(layout.size() == 2 && layout[0].cfg.bitSpacePower == kBsp &&
                    layout[0].cfg.lookaheadBits == kFull &&
                    layout[1].cfg.bitSpacePower == 11 &&
                    layout[1].cfg.lookaheadBits == 10,
                "layout-copy case did not change the separate empty level");
        check_membership();
    }

    std::vector<Record> first{{discarded, {geometry.primary, geometry.foreign}, true}};
    if (mixed) first.push_back({peer, {geometry.primary}, false});
    Publish(map, geometry, first, true);
    const uint64_t expected_stable = stable.size() - 1;
    Require(Count(map, kStable) == expected_stable && Count(map, kForeign) == 1 &&
                Count(map, uninvolved) == 1 && Present(map, survivor) &&
                Present(map, foreign_guard, kForeign) &&
                Present(map, uninvolved_guard, uninvolved) &&
                (!mixed || Present(map, peer)),
            "source mutation consumed a different value's encoding or survivor");
    // Mid-epoch absence is not an oracle: a surviving narrow fingerprint can
    // legally produce false positives. Refresh survivors before exact checks.
    Publish(map, geometry, {{survivor, {geometry.primary}, false}}, true);
    if (group)
        Publish(map, geometry, {{foreign_guard, {geometry.foreign}, false}},
                true, kForeign);
    map.FinishValueWidthRefresh(kStable);
    Require(!map.ValueWidthRefreshActive(kStable) &&
                !map.ValueWidthRefreshActive(kForeign) &&
                !map.ValueWidthRefreshActive(uninvolved) &&
                Count(map, kStable) == expected_stable && Count(map, kForeign) == 1 &&
                Count(map, uninvolved) == 1 && Present(map, survivor) &&
                Present(map, foreign_guard, kForeign) &&
                Present(map, uninvolved_guard, uninvolved) &&
                !Present(map, discarded) && !Present(map, discarded, kForeign) &&
                (!mixed || Present(map, peer)),
            "closed refresh group differs from independent full-width survivors");
    std::cout << "PASS stable-refresh-membership geometry=" << geometry.name
              << " mode=" << (mixed ? "fused" : "discard")
              << " group=" << group << " rebuild=" << rebuild << '\n';
}

void RunMixedWidthRejection(bool zero_first) {
    axiom::TRLMap map(uint64_t{1} << kBsp, kFull, 3, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(kStable, kBsp, false);
    map.NotifyBucketCreatedCapped(kForeign, kBsp + 4, false);
    uint64_t stable = Hash(19, 48, 1);
    uint64_t foreign = Hash(20, 40, 2);
    map.PutHashBatch(&stable, 1, kStable, std::string());
    map.PutHashBatch(&foreign, 1, kForeign, std::string());
    const std::vector<uint16_t> values = zero_first
        ? std::vector<uint16_t>{kStable, kForeign}
        : std::vector<uint16_t>{kForeign, kStable};
    Require(!map.BeginValueWidthRefreshGroup(values),
            "mixed old widths 0 and 4 were accepted as one generation");
    Require(!map.ValueWidthRefreshActive(kStable) &&
                !map.ValueWidthRefreshActive(kForeign) &&
                map.GetValueWidth(kStable) == 0 && map.GetValueWidth(kForeign) == 4 &&
                Count(map, kStable) == 1 && Count(map, kForeign) == 1 &&
                Present(map, stable) && Present(map, foreign, kForeign),
            "rejected mixed-width group mutated routes or width metadata");
    // Rejection must leave both values able to start and complete their own
    // valid epochs, including the exhausted-width (old width zero) member.
    Require(map.BeginValueWidthRefresh(kStable) &&
                map.RefreshRoutesByHashBatch(&stable, 1, kStable),
            "mixed-width rejection poisoned the later zero-width epoch");
    map.FinishValueWidthRefresh(kStable);
    Require(map.BeginValueWidthRefresh(kForeign) &&
                map.RefreshRoutesByHashBatch(&foreign, 1, kForeign),
            "mixed-width rejection poisoned the later nonzero-width epoch");
    map.FinishValueWidthRefresh(kForeign);
    Require(map.GetValueWidth(kStable) == kFull &&
                map.GetValueWidth(kForeign) == kFull &&
                Count(map, kStable) == 1 && Count(map, kForeign) == 1 &&
                Present(map, stable) && Present(map, foreign, kForeign),
            "post-rejection valid epochs changed their physical source model");
    std::cout << "PASS stable-refresh-mixed-width-rejection zero_first="
              << zero_first << '\n';
}

void RunRelabelRefresh() {
    constexpr uint16_t old_value = 1;
    constexpr uint16_t new_value = 2;
    uint64_t hash = Hash(19, 48, 1);
    for (bool with_sibling : {false, true}) {
        axiom::TRLMap::LevelConfig resident;
        resident.bitSpacePower = kBsp;
        resident.lookaheadBits = kFull;
        resident.valueBits = 0;
        resident.valueMin = old_value;
        resident.valueMax = old_value;
        std::vector<axiom::TRLMap::LevelConfig> levels{resident};
        if (with_sibling) {
            auto sibling = resident;
            sibling.valueMin = new_value;
            sibling.valueMax = new_value;
            levels.push_back(sibling);
        }
        axiom::TRLMap map(levels);
        map.SetInsertDeltaCap(0);
        map.NotifyBucketCreatedCapped(old_value, kBsp + 4, false);
        map.PutHashBatch(&hash, 1, old_value, std::string());
        Require(map.BeginValueWidthRefresh(old_value),
                "could not begin resident epoch before relabel");
        if (with_sibling) {
            // Empty levels may own epoch metadata too. Starting this second
            // epoch makes a missed retarget of the sibling cfg observable.
            map.NotifyBucketCreatedCapped(new_value, kBsp + 4, false);
            Require(map.BeginValueWidthRefresh(new_value),
                    "could not begin empty sibling epoch before relabel");
        }
        Require(map.CanRelabelLevelValue(0, new_value) &&
                    map.RelabelLevelValue(0, new_value),
                "active single-value epoch blocked an otherwise valid relabel");
        const auto layout = map.GetLevelLayout();
        Require(layout.size() == (with_sibling ? 2u : 1u) &&
                    layout[0].cfg.valueMin == new_value &&
                    layout[0].cfg.valueMax == new_value &&
                    layout[0].cfg.valueBits == 0 &&
                    RefreshesLevelValue(map, 0, new_value) &&
                    !RefreshesLevelValue(map, 0, old_value) &&
                    map.ValueWidthRefreshActive(new_value) &&
                    map.ValueWidthRefreshActive(old_value) == with_sibling &&
                    Count(map, new_value) == 1 && Count(map, old_value) == 0 &&
                    Present(map, hash, new_value) && !Present(map, hash, old_value),
                "resident relabel did not move epoch membership with its route");
        if (with_sibling) {
            Require(layout[1].cfg.valueMin == old_value &&
                        layout[1].cfg.valueMax == old_value &&
                        RefreshesLevelValue(map, 1, old_value) &&
                        !RefreshesLevelValue(map, 1, new_value),
                    "empty sibling's epoch retained its previous value ID");
            map.FinishValueWidthRefresh(old_value);
            Require(!map.ValueWidthRefreshActive(old_value) &&
                        map.ValueWidthRefreshActive(new_value),
                    "finishing empty sibling cleared the resident epoch");
        }
        Require(map.RefreshRoutesByHashBatch(&hash, 1, new_value),
                "relabeled old-prefix route could not be refreshed under its new ID");
        map.FinishValueWidthRefresh(new_value);
        Require(!map.ValueWidthRefreshActive(old_value) &&
                    !map.ValueWidthRefreshActive(new_value) &&
                    map.GetValueWidth(new_value) == kFull &&
                    Count(map, new_value) == 1 && Count(map, old_value) == 0 &&
                    Present(map, hash, new_value) && !Present(map, hash, old_value),
                "relabel/refresh completion changed the one-route source model");
        std::cout << "PASS stable-refresh-relabel empty_sibling=" << with_sibling << '\n';
    }
}

// Independent integrated model of the negative-source case preserved at:
// /mnt/nvme1/axiom-stable-route-refresh-repro.20261013.203800/test_active_refresh_quotient_widen_r2.cpp
// One physical route is enough: full remainder64 is stored as old-prefix8.
// Interpreting that old entry at registry width7 sends it to the wrong child.
void RunImmutableEpochGeometry(bool prepared_origin) {
    using Result = axiom::TRLMap::RegenerationCapacityResult;
    // Request exactly beyond the implementation's capacity boundary. The
    // validated slot-cost model can change without changing this invariant.
    const auto beyond_capacity = [](uint8_t bsp) {
        return static_cast<uint64_t>(static_cast<double>(uint64_t{1} << bsp) *
            axiom::TRLMap::kMemoryOptimalMaxFill) + 1u;
    };
    axiom::TRLMap::LevelConfig initial;
    initial.bitSpacePower = kBsp;
    initial.lookaheadBits = kFull;
    initial.valueBits = 0;
    initial.valueMin = initial.valueMax = kStable;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{initial});
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(kStable, kBsp + 4, false);
    uint64_t hash = Hash(19, 64, 1);
    map.PutHashBatch(&hash, 1, kStable, std::string());
    Require(Count(map, kStable) == 1 && Present(map, hash),
            "immutable-epoch initial capped witness differs");
    uint32_t established = 0;
    if (prepared_origin) {
        Require(map.PrepareLevelCapacityForRegeneration(
                    0, beyond_capacity(kBsp), kBsp + kFull + 1, &established) ==
                    Result::kReady && established == 22,
                "could not establish actual prepared regeneration geometry");
        Require(map.GetLevelLayout()[0].cfg.bitSpacePower > kBsp &&
                    map.SettleReleasedMigrationForSource(0) &&
                    !map.GetMemoryBreakdown().migrating &&
                    map.ValueWidthRefreshActive(kStable),
                "physical split did not leave its prepared refresh epoch active");
    } else {
        Require(map.BeginValueWidthRefresh(kStable),
                "could not begin immutable manual refresh epoch");
    }
    const auto epoch = map.GetLevelLayout()[0].cfg;
    const uint32_t actual_k = uint32_t{epoch.bitSpacePower} + epoch.lookaheadBits;
    auto check_epoch = [&] {
        const auto layout = map.GetLevelLayout();
        Require(layout.size() == 1 &&
                    layout[0].cfg.bitSpacePower == epoch.bitSpacePower &&
                    layout[0].cfg.lookaheadBits == epoch.lookaheadBits &&
                    layout[0].cfg.alt_width == epoch.alt_width &&
                    layout[0].cfg.valueMin == kStable &&
                    layout[0].cfg.valueMax == kStable &&
                    RefreshesLevelValue(map, 0, kStable) &&
                    map.ValueWidthRefreshActive(kStable) &&
                    map.GetValueWidth(kStable) == epoch.lookaheadBits &&
                    !map.GetMemoryBreakdown().migrating &&
                    Count(map, kStable) == 1 && Present(map, hash),
                "active epoch advisory request changed geometry or its old witness");
    };
    check_epoch();
    for (uint32_t advisory : {actual_k + 1, actual_k - 1}) {
        established = 0;
        Require(map.PrepareLevelCapacityForRegeneration(0, 1, advisory, &established) ==
                    Result::kReady && established == actual_k,
                "active epoch recheck did not return its actual prepared K");
        check_epoch();
    }
    const uint64_t projected = beyond_capacity(epoch.bitSpacePower);
    Require(static_cast<double>(projected) >
                static_cast<double>(uint64_t{1} << epoch.bitSpacePower) *
                    axiom::TRLMap::kMemoryOptimalMaxFill,
            "fixture's capacity request must exceed the active geometry");
    Require(map.PrepareLevelCapacityForRegeneration(
                0, projected, actual_k + 1, &established) == Result::kDeferred,
            "oversized request reshaped or rejected an in-progress refresh contract");
    check_epoch();
    for (uint32_t advisory : {actual_k + 1, actual_k - 1, actual_k}) {
        map.SetLevelEffectiveK(0, advisory);
        check_epoch();
    }
    Require(map.RefreshRoutesByHashBatch(&hash, 1, kStable),
            "unchanged epoch could not refresh its original old witness");
    map.FinishValueWidthRefresh(kStable);
    Require(!map.ValueWidthRefreshActive(kStable) &&
                Count(map, kStable) == 1 && Present(map, hash),
            "immutable epoch did not close with its one physical witness");

    // Field growth preserves the current witness's width. Restoring the field
    // immediately therefore loses no precision; both operations must resume
    // after Finish rather than leaving a permanent geometry prohibition.
    map.SetLevelEffectiveK(0, actual_k + 1);
    auto after = map.GetLevelLayout()[0].cfg;
    Require(after.bitSpacePower == epoch.bitSpacePower &&
                after.lookaheadBits == epoch.lookaheadBits + 1 &&
                Count(map, kStable) == 1 && Present(map, hash),
            "completed epoch still blocked ordinary field growth");
    map.SetLevelEffectiveK(0, actual_k);
    after = map.GetLevelLayout()[0].cfg;
    Require(after.bitSpacePower == epoch.bitSpacePower &&
                after.lookaheadBits == epoch.lookaheadBits &&
                Count(map, kStable) == 1 && Present(map, hash),
            "post-epoch field restoration changed its surviving route");
    Require(map.PrepareLevelCapacityForRegeneration(
                0, projected, actual_k + 1, &established) == Result::kReady &&
                established == actual_k + 1 &&
                map.SettleReleasedMigrationForSource(0),
            "deferred capacity request could not proceed after epoch completion");
    after = map.GetLevelLayout()[0].cfg;
    Require(after.bitSpacePower > epoch.bitSpacePower &&
                !map.GetMemoryBreakdown().migrating &&
                map.ValueWidthRefreshActive(kStable) &&
                Count(map, kStable) == 1 && Present(map, hash),
            "post-epoch quotient growth lost or duplicated the surviving witness");
    Require(map.RefreshRoutesByHashBatch(&hash, 1, kStable),
            "new capacity epoch could not refresh its sole route");
    map.FinishValueWidthRefresh(kStable);
    Require(!map.ValueWidthRefreshActive(kStable) &&
                Count(map, kStable) == 1 && Present(map, hash),
            "second epoch changed the independent one-route model");
    std::cout << "PASS stable-refresh-immutable-geometry prepared_origin="
              << prepared_origin << " initial_epoch_k=" << actual_k << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    std::string selected;
    if (argc == 3 && std::strcmp(argv[1], "--case") == 0) selected = argv[2];
    else if (argc != 1) {
        std::cerr << "usage: test_stable_refresh_mutation_provenance [--case exact-case-name]\n";
        return 2;
    }
    size_t executed = 0;
    std::string current;
    try {
        for (const auto& geometry : Geometries())
            for (bool mixed : {false, true})
                for (Shape shape : {Shape::Control, Shape::FullSuffix, Shape::LowRemainder,
                                    Shape::Multiplicity, Shape::ZeroWidth, Shape::NoEpoch}) {
                    current = std::string(geometry.name) + "-" + (mixed ? "mixed-" : "discard-") + Name(shape);
                    if (!selected.empty() && current != selected) continue;
                    std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
                    Run(geometry, mixed, shape);
                    ++executed;
                }
        // The three selections exercise distinct mutation kernels without
        // multiplying the original 36-case alias matrix by another dimension.
        const auto geometries = Geometries();
        for (bool group : {false, true}) {
            for (size_t path = 0; path < 3; ++path) {
                const Geometry& geometry = geometries[path == 1 ? 2 : 0];
                const bool mixed = path == 2;
                current = std::string(group ? "group-member-" : "uninvolved-full-") +
                    (path == 0 ? "byte" : path == 1 ? "general" : "fused");
                if (!selected.empty() && current != selected) continue;
                std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
                RunMembership(geometry, mixed, group);
                ++executed;
            }
        }
        for (bool zero_first : {true, false}) {
            current = zero_first ? "mixed-width-reject-zero-first" : "mixed-width-reject-zero-last";
            if (!selected.empty() && current != selected) continue;
            std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
            RunMixedWidthRejection(zero_first);
            ++executed;
        }
        current = "group-membership-layout-copy";
        if (selected.empty() || current == selected) {
            std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
            RunMembership(geometries[0], true, true, true);
            ++executed;
        }
        current = "singleton-refresh-relabel";
        if (selected.empty() || current == selected) {
            std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
            RunRelabelRefresh();
            ++executed;
        }
        for (bool prepared_origin : {false, true}) {
            current = prepared_origin ? "settled-refresh-prepared-contract" :
                                        "active-refresh-immutable-geometry";
            if (!selected.empty() && current != selected) continue;
            std::cerr << "[stable-refresh-provenance] case=" << current << '\n';
            RunImmutableEpochGeometry(prepared_origin);
            ++executed;
        }
        Require(executed == (selected.empty() ? 48u : 1u), "unknown/missing deterministic case");
    } catch (const std::exception& error) {
        std::cerr << "FAIL stable-refresh-provenance case=" << current << ": " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS stable-refresh-provenance cases=" << executed << '\n';
    return 0;
}
