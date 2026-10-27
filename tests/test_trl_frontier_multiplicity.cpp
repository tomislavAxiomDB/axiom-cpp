#include "trl_map.h"
#include "published_route_provenance.h"
#include "streaming_route_journal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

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

bool CheckCompactProvenanceCounts() {
    using axiom::detail::CountPublishedSourceRoutes;
    if (CountPublishedSourceRoutes(nullptr, 0, 65) != 0 ||
        CountPublishedSourceRoutes(nullptr, 19, 0) != 0)
        return false;
    // Exhaust every two-byte mask, including the unused sixteenth bit for
    // fifteen inputs. It must not change the general classifier's count.
    std::vector<uint8_t> exhaustive(2u * 65536u + 1u);
    for (unsigned bits = 0; bits < 65536u; ++bits) {
        exhaustive[1u + 2u * bits] = static_cast<uint8_t>(bits);
        exhaustive[2u + 2u * bits] = static_cast<uint8_t>(bits >> 8u);
    }
    if (CountPublishedSourceRoutes(exhaustive.data() + 1, 65536, 15) !=
            15u * 32768u ||
        CountPublishedSourceRoutes(exhaustive.data() + 1, 65536, 16) !=
            16u * 32768u)
        return false;

    uint64_t random = UINT64_C(0xa50ff653cc21b991);
    for (size_t inputs : {1u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u,
                          63u, 64u, 65u, 127u, 128u, 129u}) {
        const size_t bytes = (inputs + 7u) / 8u;
        for (size_t records : {1u, 17u, 8193u}) {
            for (size_t offset : {0u, 1u, 3u, 7u}) {
                std::vector<uint8_t> storage(offset + records * bytes);
                for (auto& byte : storage) {
                    random ^= random << 13u;
                    random ^= random >> 7u;
                    random ^= random << 17u;
                    byte = static_cast<uint8_t>(random);
                }
                const auto before = storage;
                uint64_t expected = 0;
                for (size_t i = 0; i < records; ++i)
                    for (size_t vi = 0; vi < inputs; ++vi)
                        expected += (storage[offset + i * bytes + vi / 8u] >>
                                     (vi % 8u)) & 1u;
                if (CountPublishedSourceRoutes(storage.data() + offset,
                                               records, inputs) != expected ||
                    storage != before) {
                    std::cerr << "compact provenance count mismatch inputs="
                              << inputs << " records=" << records << '\n';
                    return false;
                }
            }
        }
    }
    const uint8_t byte = 0;
    bool length_rejected = false;
    try {
        (void)CountPublishedSourceRoutes(&byte, SIZE_MAX, 9);
    } catch (const std::length_error&) { length_rejected = true; }
    return length_rejected;
}

bool CheckOrdinaryFifteenInputProvenance() {
    constexpr uint16_t destination = 15;
    constexpr size_t records = 1024;
    axiom::TRLMap map(uint64_t{1} << 14, 4, 5, 1, "", false);
    map.SetInsertDeltaCap(0);
    for (uint16_t value = 0; value <= destination; ++value)
        map.NotifyBucketCreated(value);
    std::vector<uint16_t> inputs(15);
    for (size_t i = 0; i < inputs.size(); ++i)
        inputs[i] = static_cast<uint16_t>(i);
    // Two input fragments use the same logical source value. Both physical
    // contributors must be counted and removed when both mask bits are set.
    inputs.back() = 0;
    std::array<std::vector<uint64_t>, 15> sources;
    std::vector<uint64_t> hashes(records);
    std::vector<uint8_t> masks(records * 2u + 1u);
    uint64_t source_count = 0;
    for (size_t i = 0; i < records; ++i) {
        const uint64_t hash = UINT64_C(0x9e3779b97f4a7c15) * (i + 1u);
        hashes[i] = hash;
        const unsigned bits = static_cast<unsigned>((i * 37u) & 0x7fffu) | 1u;
        masks[1u + 2u * i] = static_cast<uint8_t>(bits);
        masks[2u + 2u * i] = static_cast<uint8_t>(bits >> 8u);
        for (size_t vi = 0; vi < inputs.size(); ++vi) {
            if ((bits & (1u << vi)) == 0) continue;
            sources[inputs[vi]].push_back(hash);
            ++source_count;
        }
    }
    for (size_t value = 0; value < sources.size(); ++value)
        map.PutHashBatch(sources[value].data(), sources[value].size(),
                         static_cast<uint16_t>(value), std::string());
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data(), masks.data() + 1, records, 2, destination,
            inputs, -1, true);
        if (stats.source_routes != source_count ||
            stats.removed_routes != source_count ||
            stats.inserted_routes != records || stats.reused_routes != 0 ||
            stats.deferred_routes != 0 ||
            map.CountPackedEntriesForValuesWidthFrozen(inputs) != 0 ||
            map.CountPackedEntriesForValuesWidthFrozen({destination}) != records)
            return false;
    }
    for (uint64_t hash : hashes)
        if (!ExpectRoute(map, hash, destination, true,
                         "ordinary fifteen-input provenance")) return false;
    return true;
}

bool CheckSourceMaskWordBoundaries() {
    // Every set input position is a physical witness, even when many positions
    // name the same logical value. Separate source levels exercise projection.
    // Place the complete mask against an inaccessible page and also at a
    // deliberately unaligned address. No padding may be read as part of a word.
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return false;
    const size_t page = static_cast<size_t>(page_size);
    void* allocation = ::mmap(nullptr, page * 2, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (allocation == MAP_FAILED) return false;
    struct MappingGuard {
        void* allocation;
        size_t bytes;
        ~MappingGuard() { ::munmap(allocation, bytes); }
    } guard{allocation, page * 2};
    auto* end = static_cast<uint8_t*>(allocation) + page;
    if (::mprotect(end, page, PROT_NONE) != 0) return false;
    for (size_t inputs_count : {8u, 9u, 15u, 16u, 17u, 25u, 33u, 41u,
                               49u, 57u, 63u, 64u, 65u, 129u}) {
        // No flag, a cleared flag with an extra stride byte, and a discarded
        // output. In particular, 64 sources plus discard uses a 9-byte stride.
        for (unsigned flag_mode : {0u, 1u, 2u}) {
            const bool has_discard = flag_mode != 0;
            const bool discarded = flag_mode == 2;
            const size_t bytes = (inputs_count + has_discard + 7u) / 8u;
            if (bytes + 1 >= page) return false;
            for (size_t gap : {0u, 1u}) {
                std::vector<axiom::TRLMap::LevelConfig> levels;
                for (uint16_t value : {0u, 1u, 2u}) {
                    axiom::TRLMap::LevelConfig level;
                    level.bitSpacePower = 11;
                    level.lookaheadBits = 4;
                    level.valueBits = 0;
                    level.valueMin = level.valueMax = value;
                    levels.push_back(level);
                }
                axiom::TRLMap map(levels);
                map.SetInsertDeltaCap(0);
                for (uint16_t value : {0u, 1u, 2u}) map.NotifyBucketCreated(value);
                const uint64_t requested = UINT64_C(0x91a2c00000001234);
                const uint64_t neighbor = UINT64_C(0x91a2c00000002345);
                std::vector<uint16_t> inputs(inputs_count);
                std::array<std::vector<uint64_t>, 2> sources;
                for (auto& source : sources) source.push_back(neighbor);
                uint8_t* mask = end - bytes - gap;
                std::memset(mask, 0, bytes);
                uint64_t contributors = 0;
                for (size_t vi = 0; vi < inputs_count; ++vi) {
                    inputs[vi] = static_cast<uint16_t>(vi % 2);
                    if (flag_mode != 1 && vi % 5 != 0 && vi + 1 != inputs_count) continue;
                    mask[vi / 8] |= static_cast<uint8_t>(1u << (vi % 8));
                    sources[inputs[vi]].push_back(requested);
                    ++contributors;
                }
                if (discarded)
                    mask[inputs_count / 8] |= static_cast<uint8_t>(1u << (inputs_count % 8));
                for (uint16_t value : {0u, 1u})
                    map.PutHashBatch(sources[value].data(), sources[value].size(), value);
                uint64_t hash = requested;
                {
                    auto freeze = map.AcquireSweepWidthFreeze();
                    const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
                        &hash, mask, 1, bytes, 2, inputs, -1, true, 0, has_discard);
                    if (stats.source_routes != contributors ||
                        stats.removed_routes != contributors ||
                        stats.inserted_routes != static_cast<unsigned>(!discarded) ||
                        stats.discarded_records != static_cast<unsigned>(discarded) ||
                        map.CountPackedEntriesForValuesWidthFrozen({0}) != 1 ||
                        map.CountPackedEntriesForValuesWidthFrozen({1}) != 1 ||
                        map.CountPackedEntriesForValuesWidthFrozen({2}) !=
                            static_cast<unsigned>(!discarded)) return false;
                }
                for (size_t byte = 0; byte < bytes; ++byte)
                    if (mask[byte] != 0) return false;
                if (!ExpectRoute(map, neighbor, 0, true, "word-mask neighbor") ||
                    !ExpectRoute(map, neighbor, 1, true, "word-mask neighbor")) return false;
            }
        }
    }
    return true;
}

bool CheckIndependentProducerAliasFrontiers() {
    // Two physical source values contribute to each key. Their provenance
    // crosses an eight-byte mask boundary; the keys alias at the complete
    // source predicate but belong to independently publishing producers.
    constexpr uint16_t source = 0;
    constexpr uint16_t wide_source = 64;
    constexpr uint16_t destination = 65;
    constexpr uint64_t fast_hash = UINT64_C(0x91a2c00000001234);
    constexpr uint64_t slow_hash = UINT64_C(0x91a2c00012345678);
    constexpr size_t mask_bytes = 9;
    axiom::TRLMap map(uint64_t{1} << 14, 4, 7, 1, "", false);
    map.SetInsertDeltaCap(0);
    for (uint16_t value : {source, wide_source, destination})
        map.NotifyBucketCreated(value);
    const std::array<uint64_t, 2> source_hashes{fast_hash, slow_hash};
    for (uint16_t value : {source, wide_source}) {
        auto hashes = source_hashes;  // PutHashBatch may sort its caller's input.
        map.PutHashBatch(hashes.data(), hashes.size(), value, std::string());
    }
    std::vector<uint16_t> input_values(65);
    for (size_t i = 0; i < input_values.size(); ++i)
        input_values[i] = static_cast<uint16_t>(i);

    char directory[] = "/tmp/axiom-producer-alias-XXXXXX";
    if (::mkdtemp(directory) == nullptr) return false;
    struct DirectoryGuard {
        const char* path;
        ~DirectoryGuard() { ::rmdir(path); }
    } directory_guard{directory};
    axiom::detail::StreamingRouteJournal journal(
        std::string(directory) + "/routes", mask_bytes, nullptr, false, 2);
    auto append = [&](uint64_t hash, uint64_t page, size_t producer) {
        uint8_t* mask = journal.Append(hash, page, producer);
        mask[0] = 1;
        mask[8] = 1;
        journal.Seal();
    };
    append(fast_hash, 13, 1);
    append(slow_hash, 2, 0);
    std::array<std::atomic<uint64_t>, 2> frontiers;
    frontiers[0].store(0, std::memory_order_relaxed);
    frontiers[1].store(13, std::memory_order_release);
    auto frontier = [&](size_t producer) {
        return frontiers[producer].load(std::memory_order_acquire);
    };
    auto relocate_one = [&](uint64_t expected_hash, bool expect_early) {
        const uint8_t* records = nullptr;
        size_t count = 0;
        bool early = false;
        if (!journal.PeekPublished(2, frontier, &records, &count, &early) ||
            count != 1 || early != expect_early) {
            std::cerr << "producer alias readiness mismatch\n";
            return false;
        }
        uint64_t hash;
        std::array<uint8_t, mask_bytes> provenance;
        std::memcpy(&hash, records, sizeof(hash));
        std::memcpy(provenance.data(), records + sizeof(hash), mask_bytes);
        if (hash != expected_hash || provenance.front() != 1 ||
            provenance.back() != 1) {
            std::cerr << "producer alias provenance mismatch\n";
            return false;
        }
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            &hash, provenance.data(), 1, mask_bytes, destination, input_values,
            -1, true);
        if (stats.source_routes != 2 || stats.inserted_routes != 1 ||
            stats.removed_routes != 2) {
            std::cerr << "producer alias route conservation mismatch\n";
            return false;
        }
        journal.Consume();
        return true;
    };

    if (!relocate_one(fast_hash, true)) return false;
    if (!ExpectRoute(map, fast_hash, destination, true, "fast producer") ||
        !ExpectRoute(map, slow_hash, source, true, "unpublished slow producer") ||
        !ExpectRoute(map, slow_hash, wide_source, true, "unpublished wide source"))
        return false;
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({source, wide_source}) != 2 ||
            map.CountPackedEntriesForValuesWidthFrozen({destination}) != 1)
            return false;
    }
    // Finishing the fast producer does not authorize the next block, whose
    // data belongs solely to the still-unpublished slow producer.
    frontiers[1].store(UINT64_MAX, std::memory_order_release);
    const uint8_t* records = nullptr;
    size_t count = 0;
    if (journal.PeekPublished(2, frontier, &records, &count)) {
        std::cerr << "finished producer released another producer's routes\n";
        return false;
    }
    frontiers[0].store(2, std::memory_order_release);
    if (!relocate_one(slow_hash, false)) return false;
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        if (map.CountPackedEntriesForValuesWidthFrozen({source, wide_source}) != 0 ||
            map.CountPackedEntriesForValuesWidthFrozen({destination}) != 2 ||
            journal.readable_records() != 0)
            return false;
    }
    return ExpectRoute(map, fast_hash, destination, true, "both producers") &&
           ExpectRoute(map, slow_hash, destination, true, "both producers");
}

bool CheckTombstoneRetirement() {
    constexpr uint64_t dead = UINT64_C(0x91a2c00000001234);
    constexpr uint64_t live = UINT64_C(0x91a2c00000002345);
    constexpr uint64_t later = UINT64_C(0x91a2c00000003456);
    for (size_t inputs_count : {1u, 8u, 9u, 16u}) {
        for (bool stable : {false, true}) {
            for (bool refresh : {false, true}) {
                if (refresh && !stable) continue;
                axiom::TRLMap map(uint64_t{1} << 14, 4, 5, 1, "", false);
                map.SetInsertDeltaCap(0);
                const uint16_t destination = stable ? 0 : 31;
                std::vector<uint16_t> inputs(inputs_count);
                for (size_t i = 0; i < inputs.size(); ++i) {
                    inputs[i] = static_cast<uint16_t>(i);
                    map.NotifyBucketCreated(inputs[i]);
                }
                if (!stable) map.NotifyBucketCreated(destination);
                std::vector<uint64_t> resident{dead, live, later};
                map.PutHashBatch(resident.data(), resident.size(), 0, std::string());
                if (refresh) {
                    if (!map.EnsureLevelCapacity(0, 20000)) return false;
                    const auto layout = map.GetLevelLayout();
                    map.SetLevelEffectiveK(0, layout[0].cfg.bitSpacePower +
                        layout[0].cfg.lookaheadBits + 1u);
                    if (!map.BeginValueWidthRefresh(destination)) return false;
                }
                const size_t bytes = (inputs_count + 8u) / 8u;
                std::vector<uint64_t> output{dead, live};
                std::vector<uint8_t> masks(output.size() * bytes, 0);
                masks[0] = masks[bytes] = 1;
                masks[inputs_count / 8] |= uint8_t{1} << (inputs_count % 8);
                {
                    auto freeze = map.AcquireSweepWidthFreeze();
                    const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
                        output.data(), masks.data(), output.size(), bytes,
                        destination, inputs, -1, true, 0, true);
                    if (stats.discarded_records != 1 || stats.source_routes != 2 ||
                        stats.inserted_routes != static_cast<unsigned>(!stable) ||
                        stats.reused_routes != static_cast<unsigned>(stable) ||
                        stats.removed_routes != (stable ? 1u : 2u) ||
                        map.CountPackedEntriesForValuesWidthFrozen({0}) != (stable ? 2u : 1u))
                        return false;
                }
                // The unprocessed key aliases the discarded key in the map.
                // Exact multiplicity must preserve its source witness.
                if (!ExpectRoute(map, later, 0, true, "discarded alias neighbor")) return false;
                uint64_t remaining = later;
                std::vector<uint8_t> remaining_mask(bytes, 0);
                remaining_mask[0] = 1;
                {
                    auto freeze = map.AcquireSweepWidthFreeze();
                    (void)map.RelocatePublishedHashBatchWidthFrozen(
                        &remaining, remaining_mask.data(), 1, bytes,
                        destination, inputs, -1, true, 0, true);
                }
                if (refresh) map.FinishValueWidthRefresh(destination);
                {
                    auto freeze = map.AcquireSweepWidthFreeze();
                    if (map.CountPackedEntriesForValuesWidthFrozen({destination}) != 2)
                        return false;
                    std::vector<uint64_t> gone{live, later};
                    std::vector<uint8_t> deleted(gone.size(), 3); // contributor + discard
                    const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
                        gone.data(), deleted.data(), gone.size(), 1,
                        destination, {destination}, -1, true, 0, true);
                    if (stats.discarded_records != 2 || stats.removed_routes != 2 ||
                        stats.inserted_routes != 0 || stats.reused_routes != 0 ||
                        map.CountPackedEntriesForValuesWidthFrozen({destination}) != 0)
                        return false;
                }
                if (!map.GetByHash(live).empty() || !map.GetByHash(later).empty()) return false;
            }
        }
    }
    return true;
}

}  // namespace

int main() {
    if (!CheckSourceMaskWordBoundaries()) {
        std::cerr << "bounded source-mask projection failed\n";
        return 1;
    }
    if (!CheckTombstoneRetirement()) {
        std::cerr << "covered tombstone route retirement failed\n";
        return 1;
    }

    if (!CheckCompactProvenanceCounts() ||
        !CheckOrdinaryFifteenInputProvenance()) return 1;
    if (!CheckIndependentProducerAliasFrontiers()) return 1;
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
    constexpr uint64_t kNewcomer =
        kNextWidthAlias ^ UINT64_C(0x0000000000abc000);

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
            stats.removed_routes != 1 ||
            stats.insert_locks.acquisitions == 0 ||
            stats.remove_locks.acquisitions == 0 ||
            stats.insert_locks.contended != 0 ||
            stats.remove_locks.contended != 0 ||
            stats.insert_locks.wait_ns != 0 ||
            stats.remove_locks.wait_ns != 0) return 1;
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
    std::vector<uint64_t> reused_incoming{kFirst, kNextWidthAlias};
    reuse_map.PutHashBatch(reused_resident.data(), reused_resident.size(),
                           kSource, std::string());
    reuse_map.PutHashBatch(reused_incoming.data(), reused_incoming.size(),
                           kDestination, std::string());
    {
        auto freeze = reuse_map.AcquireSweepWidthFreeze();
        // The upper-only third hash exercises action-filtered destination
        // insertion outside a width epoch: the two resident witnesses are
        // reused, while only this newcomer is prepended through the compact
        // insertion kernel.
        std::vector<uint64_t> output{kLater, kFirst, kNextWidthAlias};
        std::vector<uint8_t> provenance{0x01, 0x03, 0x02};
        const auto stats = reuse_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kSource, {kSource, kDestination});
        if (stats.source_routes != 4 || stats.inserted_routes != 1 ||
            stats.reused_routes != 2 || stats.refreshed_routes != 0 ||
            stats.removed_routes != 2) return 1;
    }
    {
        auto freeze = reuse_map.AcquireSweepWidthFreeze();
        if (reuse_map.CountPackedEntriesForValuesWidthFrozen({kSource}) != 3 ||
            reuse_map.CountPackedEntriesForValuesWidthFrozen({kDestination}) != 0)
            return 1;
    }
    if (!ExpectRoute(reuse_map, kNextWidthAlias, kSource, true,
                     "stable-bottom newcomer without width epoch") ||
        !ExpectRoute(reuse_map, kNextWidthAlias, kDestination, false,
                     "stable-bottom retired upper newcomer"))
        return 1;

    // During a stable-width regeneration, two physical resident fragments plus
    // one upper contributor collapse to one full-width stable witness. One old
    // witness is rewritten, not generated and subsequently deleted.
    axiom::TRLMap stable_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    stable_map.SetInsertDeltaCap(0);
    stable_map.NotifyBucketCreated(kSource);
    stable_map.NotifyBucketCreated(kDestination);
    std::vector<uint64_t> resident_twice{
        kFirst, kFirst, kNextWidthAlias, kNextWidthAlias};
    std::vector<uint64_t> incoming{kFirst, kNextWidthAlias, kNewcomer};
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
        // One upper-only newcomer shares the same destination slot and
        // full-width suffix as a retained resident. It must be appended before
        // the fused refresh scans the run; [old][full] ordering ensures the
        // old-width witnesses are claimed first and the newcomer survives.
        std::vector<uint64_t> output{kNewcomer, kNextWidthAlias, kFirst};
        std::vector<uint8_t> provenance{0x04, 0x07, 0x07};
        // Repeated kSource values model two physical recovery fragments that
        // share the one stable logical bottom identity.
        std::vector<uint16_t> values{kSource, kSource, kDestination};
        const auto stats = stable_map.RelocatePublishedHashBatchWidthFrozen(
            output.data(), provenance.data(), output.size(), 1,
            kSource, values);
        if (stats.source_routes != 7 || stats.inserted_routes != 1 ||
            stats.reused_routes != 2 || stats.refreshed_routes != 2 ||
            stats.fused_routes != 3 || stats.removed_routes != 5 ||
            stats.fused_locks.acquisitions == 0 ||
            stats.fused_locks.contended != 0 ||
            stats.fused_locks.wait_ns != 0) return 1;
    }
    stable_map.FinishValueWidthRefresh(kSource);
    {
        auto freeze = stable_map.AcquireSweepWidthFreeze();
        const uint64_t stable_entries =
            stable_map.CountPackedEntriesForValuesWidthFrozen({kSource});
        const uint64_t incoming_entries =
            stable_map.CountPackedEntriesForValuesWidthFrozen({kDestination});
        if (stable_entries != 3 || incoming_entries != 0) {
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
        !ExpectRoute(stable_map, kNewcomer, kSource, true,
                     "stable-bottom newcomer") ||
        !ExpectRoute(stable_map, kFirst, kDestination, false,
                     "stable-bottom frontier") ||
        !ExpectRoute(stable_map, kNewcomer, kDestination, false,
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

    // Sparse published insertion must preserve long packed intervals between
    // changed slots. Populate one chunk with multi-entry destination runs,
    // then relocate a few source hashes into occupied and empty slots. This
    // exercises interval-coalesced copies, new run creation, and prepending to
    // an existing run in the same atomic chunk rebuild.
    axiom::TRLMap interval_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    interval_map.SetInsertDeltaCap(0);
    interval_map.NotifyBucketCreated(kSource);
    interval_map.NotifyBucketCreated(kDestination);
    auto hash_for = [](uint32_t slot, uint32_t lookahead, uint64_t salt) {
        return (static_cast<uint64_t>(slot) << (64 - 14)) |
               (static_cast<uint64_t>(lookahead) << (64 - 14 - 4)) |
               (salt & ((uint64_t{1} << (64 - 14 - 4)) - 1u));
    };
    std::vector<uint64_t> interval_resident;
    for (uint32_t slot = 3; slot < 4096; slot += 5) {
        interval_resident.push_back(hash_for(slot, 1, slot));
        interval_resident.push_back(hash_for(slot, 2, slot + 1u));
    }
    std::vector<uint64_t> interval_newcomers;
    for (uint32_t slot : {3u, 4u, 103u, 104u, 2003u, 2004u, 4088u, 4090u})
        interval_newcomers.push_back(hash_for(slot, 7, slot + 2u));
    interval_map.PutHashBatch(interval_resident.data(),
                              interval_resident.size(), kDestination,
                              std::string());
    interval_map.PutHashBatch(interval_newcomers.data(),
                              interval_newcomers.size(), kSource,
                              std::string());
    {
        auto freeze = interval_map.AcquireSweepWidthFreeze();
        std::vector<uint8_t> provenance(interval_newcomers.size(), 0x01);
        const auto stats = interval_map.RelocatePublishedHashBatchWidthFrozen(
            interval_newcomers.data(), provenance.data(),
            interval_newcomers.size(), 1, kDestination, {kSource});
        if (stats.source_routes != interval_newcomers.size() ||
            stats.inserted_routes != interval_newcomers.size() ||
            stats.reused_routes != 0 ||
            stats.removed_routes != interval_newcomers.size()) return 1;
        if (interval_map.CountPackedEntriesForValuesWidthFrozen({kSource}) != 0 ||
            interval_map.CountPackedEntriesForValuesWidthFrozen({kDestination}) !=
                interval_resident.size() + interval_newcomers.size()) return 1;
    }
    for (uint64_t hash : interval_newcomers) {
        if (!ExpectRoute(interval_map, hash, kDestination, true,
                         "interval-coalesced newcomer") ||
            !ExpectRoute(interval_map, hash, kSource, false,
                         "interval-coalesced source")) return 1;
    }

    // A stable regeneration is delivered as multiple published frontiers.
    // The first frontier refreshes sparse resident witnesses while leaving
    // long old-width intervals for later frontiers; the second consumes the
    // rest before the epoch closes. Both must preserve exact multiplicity.
    axiom::TRLMap fused_interval_map(
        uint64_t{1} << 14, 4, 4, 1, "", false);
    fused_interval_map.SetInsertDeltaCap(0);
    fused_interval_map.NotifyBucketCreated(kSource);
    fused_interval_map.NotifyBucketCreated(kDestination);
    std::vector<uint64_t> fused_interval_resident;
    for (uint32_t slot = 3; slot < 4096; slot += 7)
        fused_interval_resident.push_back(hash_for(slot, 1, slot));
    std::vector<uint64_t> fused_interval_newcomers;
    for (uint32_t slot : {4u, 104u, 1004u, 2004u, 3004u, 4090u})
        fused_interval_newcomers.push_back(hash_for(slot, 7, slot + 3u));
    fused_interval_map.PutHashBatch(
        fused_interval_resident.data(), fused_interval_resident.size(),
        kSource, std::string());
    fused_interval_map.PutHashBatch(
        fused_interval_newcomers.data(), fused_interval_newcomers.size(),
        kDestination, std::string());
    if (!fused_interval_map.EnsureLevelCapacity(0, 20000)) return 1;
    const auto fused_interval_layout = fused_interval_map.GetLevelLayout();
    if (fused_interval_layout.empty()) return 1;
    fused_interval_map.SetLevelEffectiveK(
        0, static_cast<uint32_t>(
               fused_interval_layout[0].cfg.bitSpacePower) +
               static_cast<uint32_t>(
                   fused_interval_layout[0].cfg.lookaheadBits) + 1u);
    if (!fused_interval_map.BeginValueWidthRefresh(kSource)) return 1;

    std::vector<uint64_t> first_frontier;
    std::vector<uint8_t> first_provenance;
    std::vector<uint64_t> second_frontier;
    std::vector<uint8_t> second_provenance;
    for (size_t i = 0; i < fused_interval_resident.size(); ++i) {
        if (i % 97u == 0) {
            first_frontier.push_back(fused_interval_resident[i]);
            first_provenance.push_back(0x01);
        } else {
            second_frontier.push_back(fused_interval_resident[i]);
            second_provenance.push_back(0x01);
        }
    }
    for (uint64_t hash : fused_interval_newcomers) {
        first_frontier.push_back(hash);
        first_provenance.push_back(0x02);
    }
    {
        auto freeze = fused_interval_map.AcquireSweepWidthFreeze();
        const auto stats =
            fused_interval_map.RelocatePublishedHashBatchWidthFrozen(
                first_frontier.data(), first_provenance.data(),
                first_frontier.size(), 1, kSource,
                {kSource, kDestination});
        if (stats.inserted_routes != fused_interval_newcomers.size() ||
            stats.reused_routes + fused_interval_newcomers.size() !=
                first_frontier.size() ||
            stats.refreshed_routes != stats.reused_routes ||
            stats.fused_routes != first_frontier.size() ||
            stats.removed_routes != fused_interval_newcomers.size()) return 1;
    }
    {
        auto freeze = fused_interval_map.AcquireSweepWidthFreeze();
        const auto stats =
            fused_interval_map.RelocatePublishedHashBatchWidthFrozen(
                second_frontier.data(), second_provenance.data(),
                second_frontier.size(), 1, kSource,
                {kSource, kDestination});
        if (stats.inserted_routes != 0 ||
            stats.reused_routes != second_frontier.size() ||
            stats.refreshed_routes != second_frontier.size() ||
            stats.fused_routes != second_frontier.size() ||
            stats.removed_routes != 0) return 1;
    }
    fused_interval_map.FinishValueWidthRefresh(kSource);
    {
        auto freeze = fused_interval_map.AcquireSweepWidthFreeze();
        if (fused_interval_map.CountPackedEntriesForValuesWidthFrozen(
                {kSource}) != fused_interval_resident.size() +
                                  fused_interval_newcomers.size() ||
            fused_interval_map.CountPackedEntriesForValuesWidthFrozen(
                {kDestination}) != 0) return 1;
    }
    for (uint64_t hash : fused_interval_resident) {
        if (!ExpectRoute(fused_interval_map, hash, kSource, true,
                         "fused interval resident")) return 1;
    }
    for (uint64_t hash : fused_interval_newcomers) {
        if (!ExpectRoute(fused_interval_map, hash, kSource, true,
                         "fused interval newcomer") ||
            !ExpectRoute(fused_interval_map, hash, kDestination, false,
                         "fused interval retired source")) return 1;
    }

    // The direct compact stream is not limited by RemoveBatchItem's former
    // 64-bit consumed mask. Sixty-five identical physical fragments must each
    // consume one anonymous packed witness while the destination is inserted
    // exactly once.
    axiom::TRLMap wide_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    wide_map.SetInsertDeltaCap(0);
    wide_map.NotifyBucketCreated(kSource);
    wide_map.NotifyBucketCreated(kDestination);
    const uint64_t compact_scratch =
        axiom::TRLMap::PublishedRelocationScratchUpperBound(1, 9, false);
    constexpr uint64_t kAccountingBatch = 65536;
    const uint64_t direct_insert_scratch =
        axiom::TRLMap::PublishedRelocationScratchUpperBound(
            kAccountingBatch, 1, false);
    const uint64_t stable_insert_scratch =
        axiom::TRLMap::PublishedRelocationScratchUpperBound(
            kAccountingBatch, 1, true);
    if (compact_scratch >= 65u * 40u ||
        direct_insert_scratch != kAccountingBatch * 8u + 8u * 24u ||
        stable_insert_scratch != kAccountingBatch * 9u + 8u * 24u) {
        std::cerr << "published relocation scratch accounting mismatch\n";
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

    // A complete source level remains readable while destination batches are
    // installed. Exact provenance is accumulated instead of mutating that
    // source per hash; the terminal population proof permits one level reset.
    axiom::TRLMap::LevelConfig bulk_source_cfg;
    bulk_source_cfg.bitSpacePower = 14;
    bulk_source_cfg.lookaheadBits = 4;
    bulk_source_cfg.valueBits = 0;
    bulk_source_cfg.valueMin = 0;
    bulk_source_cfg.valueMax = 0;
    axiom::TRLMap::LevelConfig bulk_destination_cfg = bulk_source_cfg;
    bulk_destination_cfg.valueMin = 1;
    bulk_destination_cfg.valueMax = 1;
    axiom::TRLMap bulk_map(
        std::vector<axiom::TRLMap::LevelConfig>{
            bulk_source_cfg, bulk_destination_cfg},
        1, "", false);
    bulk_map.SetInsertDeltaCap(0);
    // One source in each two-bit high-hash domain. The retirement test below
    // proves that a committed domain disappears independently while every
    // not-yet-committed domain remains readable.
    std::vector<uint64_t> bulk_hashes{
        UINT64_C(0x1000000000001234),
        UINT64_C(0x5000000000005678),
        UINT64_C(0x9000000000009abc),
        UINT64_C(0xd00000000000def0)};
    bulk_map.PutHashBatch(
        bulk_hashes.data(), bulk_hashes.size(), 0, std::string());
    uint64_t bulk_inserted = 0;
    {
        auto freeze = bulk_map.AcquireSweepWidthFreeze();
        std::vector<uint8_t> provenance(bulk_hashes.size(), 0x01);
        const auto stats = bulk_map.RelocatePublishedHashBatchWidthFrozen(
            bulk_hashes.data(), provenance.data(), bulk_hashes.size(), 1,
            1, {0}, /*deferred_source_level=*/0);
        if (stats.source_routes != bulk_hashes.size() ||
            stats.inserted_routes != bulk_hashes.size() ||
            stats.reused_routes != 0 || stats.removed_routes != 0 ||
            stats.deferred_routes != bulk_hashes.size()) {
            std::cerr << "bulk relocation accounting mismatch\n";
            return 1;
        }
        if (bulk_map.GetLevelPackedEntryCount(0) != bulk_hashes.size() ||
            bulk_map.GetLevelPackedEntryCount(1) != bulk_hashes.size()) {
            std::cerr << "bulk relocation did not preserve coexistence\n";
            return 1;
        }
        bulk_inserted = stats.inserted_routes;
    }
    for (uint64_t hash : bulk_hashes) {
        if (!ExpectRoute(bulk_map, hash, 0, true,
                         "bulk source before terminal reset") ||
            !ExpectRoute(bulk_map, hash, 1, true,
                         "bulk destination before terminal reset")) {
            return 1;
        }
    }
    uint64_t bulk_retired = 0;
    constexpr unsigned kBulkDomainBits = 2;
    auto bulk_epoch = bulk_map.BeginPublishedRouteSourceRetirement(0);
    for (uint64_t domain = 0; domain < (uint64_t{1} << kBulkDomainBits);
         ++domain) {
        uint64_t expected = 0;
        for (uint64_t hash : bulk_hashes)
            expected += (hash >> (64 - kBulkDomainBits)) == domain;
        bulk_retired += bulk_map.RetirePublishedRouteSourceDomain(
            *bulk_epoch, kBulkDomainBits, domain, expected, expected);
        for (uint64_t hash : bulk_hashes) {
            const bool domain_committed =
                (hash >> (64 - kBulkDomainBits)) <= domain;
            if (!ExpectRoute(bulk_map, hash, 0, !domain_committed,
                             "source-domain retirement") ||
                !ExpectRoute(bulk_map, hash, 1, true,
                             "source-domain destination")) {
                return 1;
            }
        }
    }
    bulk_map.FinishPublishedRouteSourceRetirement(*bulk_epoch);
    if (bulk_retired != bulk_hashes.size() ||
        bulk_inserted != bulk_hashes.size() ||
        bulk_map.GetLevelPackedEntryCount(0) != 0 ||
        bulk_map.GetLevelPackedEntryCount(1) != bulk_hashes.size()) {
        std::cerr << "bulk source-domain retirement mismatch\n";
        return 1;
    }
    for (uint64_t hash : bulk_hashes) {
        if (!ExpectRoute(bulk_map, hash, 0, false,
                         "bulk source after terminal reset") ||
            !ExpectRoute(bulk_map, hash, 1, true,
                         "bulk destination after terminal reset")) {
            return 1;
        }
    }

    // Exercise the production epoch shape: disjoint domains clear in parallel,
    // concurrently decrement one packed population, and join segment reclaim
    // only after the final worker exits.
    constexpr unsigned kParallelDomainBits = 6;
    constexpr uint64_t kParallelDomains =
        uint64_t{1} << kParallelDomainBits;
    axiom::TRLMap::LevelConfig parallel_source_cfg = bulk_source_cfg;
    parallel_source_cfg.bitSpacePower = 20;
    axiom::TRLMap::LevelConfig parallel_destination_cfg =
        parallel_source_cfg;
    parallel_destination_cfg.valueMin = 1;
    parallel_destination_cfg.valueMax = 1;
    axiom::TRLMap parallel_map(
        std::vector<axiom::TRLMap::LevelConfig>{
            parallel_source_cfg, parallel_destination_cfg},
        1, "", false);
    parallel_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> parallel_hashes;
    parallel_hashes.reserve(kParallelDomains);
    for (uint64_t domain = 0; domain < kParallelDomains; ++domain) {
        parallel_hashes.push_back(
            (domain << (64 - kParallelDomainBits)) |
            UINT64_C(0x0000000000001234));
    }
    parallel_map.PutHashBatch(
        parallel_hashes.data(), parallel_hashes.size(), 0, std::string());
    {
        auto freeze = parallel_map.AcquireSweepWidthFreeze();
        std::vector<uint8_t> provenance(parallel_hashes.size(), 0x01);
        const auto stats =
            parallel_map.RelocatePublishedHashBatchWidthFrozen(
                parallel_hashes.data(), provenance.data(),
                parallel_hashes.size(), 1, 1, {0},
                /*deferred_source_level=*/0);
        if (stats.deferred_routes != parallel_hashes.size() ||
            stats.inserted_routes != parallel_hashes.size()) {
            std::cerr << "parallel source setup mismatch\n";
            return 1;
        }
    }
    auto parallel_epoch =
        parallel_map.BeginPublishedRouteSourceRetirement(0);
    std::atomic<uint64_t> next_domain{0};
    std::atomic<uint64_t> parallel_retired{0};
    std::atomic<bool> parallel_failed{false};
    std::vector<std::thread> retirement_workers;
    for (size_t worker = 0; worker < 8; ++worker) {
        retirement_workers.emplace_back([&] {
            try {
                for (;;) {
                    const uint64_t domain =
                        next_domain.fetch_add(1, std::memory_order_relaxed);
                    if (domain >= kParallelDomains) break;
                    parallel_retired.fetch_add(
                        parallel_map.RetirePublishedRouteSourceDomain(
                            *parallel_epoch, kParallelDomainBits, domain,
                            /*expected_routes=*/1,
                            /*transient_duplicate_routes=*/1),
                        std::memory_order_relaxed);
                }
            } catch (...) {
                parallel_failed.store(true, std::memory_order_relaxed);
            }
        });
    }
    for (auto& worker : retirement_workers) worker.join();
    parallel_map.FinishPublishedRouteSourceRetirement(*parallel_epoch);
    if (parallel_failed.load(std::memory_order_relaxed) ||
        parallel_retired.load(std::memory_order_relaxed) !=
            parallel_hashes.size() ||
        parallel_map.GetLevelPackedEntryCount(0) != 0 ||
        parallel_map.GetLevelPackedEntryCount(1) != parallel_hashes.size()) {
        std::cerr << "parallel source-domain retirement mismatch\n";
        return 1;
    }

    // A route cohort concatenates several key-range journals before the
    // coupled radix. Equal full hashes can therefore arrive more than once in
    // one batch even though the corresponding keys came from disjoint ranges.
    // Preserve every anonymous packed witness and destination multiplicity;
    // coalescing is a chunk-rebuild optimization, never hash deduplication.
    axiom::TRLMap cohort_map(
        std::vector<axiom::TRLMap::LevelConfig>{
            bulk_source_cfg, bulk_destination_cfg},
        1, "", false);
    cohort_map.SetInsertDeltaCap(0);
    std::vector<uint64_t> cohort_sources{
        kLater, kFirst, kLater, kFirst};
    cohort_map.PutHashBatch(
        cohort_sources.data(), cohort_sources.size(), 0, std::string());
    uint64_t cohort_inserted = 0;
    {
        auto freeze = cohort_map.AcquireSweepWidthFreeze();
        std::vector<uint8_t> provenance(cohort_sources.size(), 0x01);
        const auto stats = cohort_map.RelocatePublishedHashBatchWidthFrozen(
            cohort_sources.data(), provenance.data(), cohort_sources.size(),
            1, 1, {0}, /*deferred_source_level=*/0);
        if (stats.source_routes != cohort_sources.size() ||
            stats.inserted_routes != cohort_sources.size() ||
            stats.reused_routes != 0 || stats.removed_routes != 0 ||
            stats.deferred_routes != cohort_sources.size() ||
            cohort_map.GetLevelPackedEntryCount(0) !=
                cohort_sources.size() ||
            cohort_map.GetLevelPackedEntryCount(1) !=
                cohort_sources.size()) {
            std::cerr << "coalesced route cohort lost collision multiplicity\n";
            return 1;
        }
        cohort_inserted = stats.inserted_routes;
    }
    cohort_map.RetirePublishedRouteSourceLevel(
        0, cohort_sources.size(), cohort_inserted);
    if (cohort_map.GetLevelPackedEntryCount(0) != 0 ||
        cohort_map.GetLevelPackedEntryCount(1) != cohort_sources.size()) {
        std::cerr << "coalesced route cohort retirement mismatch\n";
        return 1;
    }

    // Sparse source frontiers leave long untouched packed intervals on both
    // sides of the changed runs. The first two passes remove one witness from
    // selected two-entry runs, then empty those runs; the final pass consumes
    // every survivor. Check exact counts and all still-live source witnesses.
    axiom::TRLMap sparse_source_map(uint64_t{1} << 14, 4, 4, 1, "", false);
    sparse_source_map.SetInsertDeltaCap(0);
    sparse_source_map.NotifyBucketCreated(kSource);
    sparse_source_map.NotifyBucketCreated(kDestination);
    std::vector<uint64_t> sparse_all;
    std::vector<uint64_t> sparse_first;
    std::vector<uint64_t> sparse_second;
    std::vector<uint64_t> sparse_remaining;
    for (uint32_t slot = 3; slot < 8000; slot += 3) {
        for (uint32_t la : {1u, 2u}) {
            const uint64_t hash = hash_for(slot, la, slot + la);
            sparse_all.push_back(hash);
            if ((slot / 3u) % 97u != 0) sparse_remaining.push_back(hash);
            else if (la == 1u) sparse_first.push_back(hash);
            else sparse_second.push_back(hash);
        }
    }
    sparse_source_map.PutHashBatch(sparse_all.data(), sparse_all.size(),
                                   kSource, std::string());
    size_t sparse_moved = 0;
    for (auto* frontier : {&sparse_first, &sparse_second, &sparse_remaining}) {
        {
            auto freeze = sparse_source_map.AcquireSweepWidthFreeze();
            std::vector<uint8_t> provenance(frontier->size(), 1);
            const auto stats = sparse_source_map.RelocatePublishedHashBatchWidthFrozen(
                frontier->data(), provenance.data(), frontier->size(), 1,
                kDestination, {kSource}, -1, true);
            sparse_moved += frontier->size();
            if (stats.removed_routes != frontier->size() ||
                sparse_source_map.CountPackedEntriesForValuesWidthFrozen({kSource}) !=
                    sparse_all.size() - sparse_moved ||
                sparse_source_map.CountPackedEntriesForValuesWidthFrozen({kDestination}) !=
                    sparse_moved) return 1;
        }
        for (uint64_t hash : *frontier)
            if (!ExpectRoute(sparse_source_map, hash, kDestination, true,
                             "coalesced source interval destination")) return 1;
        if (frontier != &sparse_remaining)
            for (uint64_t hash : sparse_remaining)
                if (!ExpectRoute(sparse_source_map, hash, kSource, true,
                                 "untouched source interval survivor")) return 1;
    }

    std::cout << "TRLMap frontier multiplicity test passed\n";
    return 0;
}
