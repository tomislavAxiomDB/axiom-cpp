#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool Contains(const std::vector<uint16_t>& values, uint16_t wanted) {
    return std::find(values.begin(), values.end(), wanted) != values.end();
}

bool ExpectRoute(axiom::TRLMap& map, uint64_t hash, uint16_t value,
                 bool expected, const char* phase) {
    const bool present = Contains(map.GetByHash(hash), value);
    if (present == expected) return true;
    std::cerr << phase << ": value " << value
              << (expected ? " missing" : " unexpectedly present")
              << " for hash " << hash << '\n';
    return false;
}

}  // namespace

int main() {
    // bitSpacePower=14 and lookahead=4: these hashes deliberately share the
    // complete 18-bit predicate stored by the map while differing below it.
    // They model unrelated keys in different key-range/frontier batches that
    // are indistinguishable to one source value's packed route multiset.
    constexpr uint16_t kSource = 0;
    constexpr uint16_t kDestination = 1;
    constexpr uint16_t kOtherSource = 2;
    constexpr uint64_t kAliasPrefix = UINT64_C(0x91a2c00000000000);
    constexpr uint64_t kFirst = kAliasPrefix | UINT64_C(0x0000000000001234);
    constexpr uint64_t kLater = kAliasPrefix | UINT64_C(0x0000000012345678);
    // Initial K is 18 bits. This flips bit 19: the two hashes alias before a
    // quotient widen, then require distinct full-width suffix witnesses.
    constexpr uint64_t kNextWidthAlias =
        kFirst ^ (UINT64_C(1) << 45);

    axiom::TRLMap map(uint64_t{1} << 14, 4, 4, 1, "", false);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreated(kSource);
    map.NotifyBucketCreated(kDestination);
    map.NotifyBucketCreated(kOtherSource);

    std::vector<uint64_t> source_hashes{kFirst, kLater};
    std::vector<uint64_t> other_hashes{kLater};
    map.PutHashBatch(source_hashes.data(), source_hashes.size(), kSource,
                     std::string());
    map.PutHashBatch(other_hashes.data(), other_hashes.size(), kOtherSource,
                     std::string());

    {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kFirst};
        std::vector<uint8_t> provenance{0x01};
        std::vector<uint16_t> values{kSource};
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kDestination, values);
        if (stats.source_routes != 1 || stats.inserted_routes != 1 ||
            stats.reused_routes != 0 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 1) return 1;
    }

    // One anonymous source entry was consumed, but the alias class had two
    // physical contributors. The later key must retain a source candidate;
    // provenance also prevents the unrelated value from being consumed.
    if (!ExpectRoute(map, kFirst, kDestination, true, "first frontier") ||
        !ExpectRoute(map, kLater, kSource, true, "first frontier") ||
        !ExpectRoute(map, kLater, kOtherSource, true, "first frontier"))
        return 1;

    {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kLater};
        std::vector<uint8_t> provenance{0x01};
        std::vector<uint16_t> values{kSource};
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kDestination, values);
        if (stats.source_routes != 1 || stats.inserted_routes != 1 ||
            stats.reused_routes != 0 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 1) return 1;
    }

    if (!ExpectRoute(map, kLater, kDestination, true, "second frontier") ||
        !ExpectRoute(map, kLater, kSource, false, "second frontier") ||
        !ExpectRoute(map, kLater, kOtherSource, true, "second frontier"))
        return 1;

    // Stable-bottom reuse: the physical generation changes but the logical
    // route does not. Retain one existing stable witness per output, remove
    // only redundant/upper contributors, and perform no destination insert.
    axiom::TRLMap reuse_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    reuse_map.SetInsertDeltaCap(0);
    reuse_map.NotifyBucketCreated(kSource);
    reuse_map.NotifyBucketCreated(kDestination);
    std::vector<uint64_t> reused_resident{kFirst, kLater};
    std::vector<uint64_t> reused_incoming{kFirst};
    reuse_map.PutHashBatch(reused_resident.data(), reused_resident.size(),
                           kSource, std::string());
    reuse_map.PutHashBatch(reused_incoming.data(), reused_incoming.size(),
                           kDestination, std::string());
    {
        auto freeze = reuse_map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kLater, kFirst};
        std::vector<uint8_t> provenance{0x01, 0x03};
        const auto stats = reuse_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kSource, {kSource, kDestination});
        if (stats.source_routes != 3 || stats.inserted_routes != 0 ||
            stats.reused_routes != 2 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 1) return 1;
    }
    {
        auto freeze = reuse_map.AcquireSweepWidthFreeze();
        if (reuse_map.CountPackedEntriesForValuesWidthFrozen({kSource}) != 2 ||
            reuse_map.CountPackedEntriesForValuesWidthFrozen({kDestination}) != 0)
            return 1;
    }

    // During a stable-width regeneration, two physical resident fragments plus
    // one upper contributor collapse to one full-width stable witness. One old
    // witness is rewritten, not generated and subsequently deleted.
    axiom::TRLMap stable_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    stable_map.SetInsertDeltaCap(0);
    stable_map.NotifyBucketCreated(kSource);
    stable_map.NotifyBucketCreated(kDestination);
    std::vector<uint64_t> resident_twice{
        kFirst, kFirst, kNextWidthAlias, kNextWidthAlias};
    std::vector<uint64_t> incoming{kFirst, kNextWidthAlias};
    stable_map.PutHashBatch(resident_twice.data(), resident_twice.size(),
                            kSource, std::string());
    stable_map.PutHashBatch(incoming.data(), incoming.size(), kDestination,
                            std::string());
    // Force a quotient widen after these routes were born. Their stored
    // lookahead is now one bit shorter than the field, exactly the resident
    // bottom condition. Inline relocation must regenerate the stable value
    // without a competing point-refresh pass.
    if (!stable_map.EnsureLevelCapacity(0, 20000)) {
        std::cerr << "could not widen stable test level\n";
        return 1;
    }
    const auto stable_layout = stable_map.GetLevelLayout();
    if (stable_layout.empty()) return 1;
    stable_map.SetLevelEffectiveK(
        0, static_cast<uint32_t>(stable_layout[0].cfg.bitSpacePower) +
               static_cast<uint32_t>(stable_layout[0].cfg.lookaheadBits) + 1u);
    if (!stable_map.BeginValueWidthRefresh(kSource)) {
        std::cerr << "could not establish stable mixed-width epoch\n";
        return 1;
    }
    {
        auto freeze = stable_map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kNextWidthAlias, kFirst};
        std::vector<uint8_t> provenance{0x07, 0x07};
        // Repeated kSource values model two physical recovery fragments that
        // share the one stable logical bottom identity.
        std::vector<uint16_t> values{kSource, kSource, kDestination};
        const auto stats = stable_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kSource, values);
        if (stats.source_routes != 6 || stats.inserted_routes != 0 ||
            stats.reused_routes != 2 || stats.refreshed_routes != 2 ||
            stats.removed_routes != 4) return 1;
    }
    stable_map.FinishValueWidthRefresh(kSource);
    {
        auto freeze = stable_map.AcquireSweepWidthFreeze();
        const uint64_t stable_entries =
            stable_map.CountPackedEntriesForValuesWidthFrozen({kSource});
        const uint64_t incoming_entries =
            stable_map.CountPackedEntriesForValuesWidthFrozen({kDestination});
        if (stable_entries != 2 || incoming_entries != 0) {
            std::cerr << "stable-bottom multiplicity mismatch: stable="
                      << stable_entries << " incoming=" << incoming_entries
                      << '\n';
            return 1;
        }
    }
    if (!ExpectRoute(stable_map, kFirst, kSource, true,
                     "stable-bottom frontier") ||
        !ExpectRoute(stable_map, kNextWidthAlias, kSource, true,
                     "stable-bottom next-width alias") ||
        !ExpectRoute(stable_map, kFirst, kDestination, false,
                     "stable-bottom frontier") ||
        !ExpectRoute(stable_map, kNextWidthAlias, kDestination, false,
                     "stable-bottom next-width alias"))
        return 1;

    // The coupled radix must carry provenance with its hash. Reverse arrival
    // order and use different sources so swapping only the hashes would retire
    // the wrong value.
    axiom::TRLMap paired_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    paired_map.SetInsertDeltaCap(0);
    paired_map.NotifyBucketCreated(kSource);
    paired_map.NotifyBucketCreated(kDestination);
    paired_map.NotifyBucketCreated(kOtherSource);
    std::vector<uint64_t> paired_source{kFirst};
    std::vector<uint64_t> paired_other{kLater};
    paired_map.PutHashBatch(paired_source.data(), paired_source.size(),
                            kSource, std::string());
    paired_map.PutHashBatch(paired_other.data(), paired_other.size(),
                            kOtherSource, std::string());
    {
        auto freeze = paired_map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kLater, kFirst};
        std::vector<uint8_t> provenance{0x02, 0x01};
        const auto stats = paired_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kDestination, {kSource, kOtherSource});
        if (stats.source_routes != 2 || stats.inserted_routes != 2 ||
            stats.reused_routes != 0 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 2) return 1;
    }
    if (!ExpectRoute(paired_map, kFirst, kDestination, true,
                     "paired-radix first") ||
        !ExpectRoute(paired_map, kLater, kDestination, true,
                     "paired-radix later") ||
        !ExpectRoute(paired_map, kFirst, kSource, false,
                     "paired-radix source") ||
        !ExpectRoute(paired_map, kLater, kOtherSource, false,
                     "paired-radix other"))
        return 1;

    // The direct compact stream is not limited by RemoveBatchItem's former
    // 64-bit consumed mask. Sixty-five identical physical fragments must each
    // consume one anonymous packed witness while the destination is inserted
    // exactly once.
    axiom::TRLMap wide_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    wide_map.SetInsertDeltaCap(0);
    wide_map.NotifyBucketCreated(kSource);
    wide_map.NotifyBucketCreated(kDestination);
    const uint64_t compact_scratch =
        axiom::TRLMap::PublishedRelocationScratchUpperBound(1, 65, 9, false);
    if (compact_scratch >= 65u * 40u ||
        compact_scratch != axiom::TRLMap::PublishedRelocationScratchUpperBound(
                               1, 1000000, 9, false)) {
        std::cerr << "published relocation scratch still scales by contributor\n";
        return 1;
    }
    std::vector<uint64_t> wide_sources(65, kFirst);
    wide_map.PutHashBatch(wide_sources.data(), wide_sources.size(),
                          kSource, std::string());
    {
        auto freeze = wide_map.AcquireSweepWidthFreeze();
        std::vector<uint64_t> output{kFirst};
        std::vector<uint8_t> provenance(9, 0xff);
        provenance.back() = 0x01;
        std::vector<uint16_t> values(65, kSource);
        const auto stats = wide_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(),
            provenance.size(), kDestination, values);
        if (stats.source_routes != 65 || stats.inserted_routes != 1 ||
            stats.reused_routes != 0 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 65) return 1;
    }
    {
        auto freeze = wide_map.AcquireSweepWidthFreeze();
        if (wide_map.CountPackedEntriesForValuesWidthFrozen({kSource}) != 0 ||
            wide_map.CountPackedEntriesForValuesWidthFrozen({kDestination}) != 1)
            return 1;
    }

    std::cout << "TRLMap frontier multiplicity test passed\n";
    return 0;
}
