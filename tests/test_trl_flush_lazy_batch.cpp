#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {

// Test access adds no production state. Setup/inspection holds the same
// freeze -> layout-writer lock order as structural publication, so private
// layout pointers remain owned without duplicating the implementation's
// translation-unit-local RCU thread registration.
struct TRLMapFlushLazyBatchTestAccess {
    static std::vector<uint8_t> Authority(TRLMap& map) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto* migration = map.layout_->levels.at(0).migration;
        if (migration == nullptr || !migration->lazy_regeneration_widen)
            throw std::runtime_error("fixture has no lazy authority namespace");
        std::vector<uint8_t> result(migration->old_num_chunks);
        for (size_t i = 0; i < result.size(); ++i)
            result[i] = migration->old_chunk_valid[i].load(std::memory_order_acquire);
        return result;
    }

    static bool MigrateParent(TRLMap& map, size_t parent) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& layout = *map.layout_;
        const auto* migration = layout.levels.at(0).migration;
        if (migration == nullptr || parent >= migration->old_num_chunks)
            throw std::runtime_error("invalid fixture parent");
        return map.MigrateLazyWidenParentWidthFrozen(
            layout, 0, layout.levels[0].baseChunk + parent, true);
    }

    static void Scalar(TRLMap& map, std::vector<uint64_t> hashes, uint16_t value) {
        // Match the public batch's once-only observations and live-value
        // charge, then use the independent scalar insertion kernel in the
        // numeric order chosen by public PutHashBatch's stable hash sort.
        map.value_entries_[value].fetch_add(hashes.size(), std::memory_order_relaxed);
        map.ObserveDistinctHashes(hashes.data(), hashes.size());
        map.ObserveDuplication(hashes.data(), hashes.size(), value);
        std::stable_sort(hashes.begin(), hashes.end());
        for (uint64_t hash : hashes) map.InsertFromHash(hash, value, false);
    }

    static TRLMap::FlushBatchSectionStats Section(
        TRLMap& map, std::vector<uint64_t> hashes, uint16_t value) {
        map.value_entries_[value].fetch_add(hashes.size(), std::memory_order_relaxed);
        map.ObserveDistinctHashes(hashes.data(), hashes.size());
        map.ObserveDuplication(hashes.data(), hashes.size(), value);
        std::stable_sort(hashes.begin(), hashes.end());
        TRLMap::FlushBatchSectionStats stats;
        map.PutHashBatchSectionImpl(hashes.data(), hashes.size(), value,
                                   false, false, false, &stats);
        return stats;
    }

    static uint64_t Observations(const TRLMap& map) {
        return map.distinct_hll_observations_.load(std::memory_order_relaxed);
    }

    static uint64_t ValueEntries(const TRLMap& map, uint16_t value) {
        return map.value_entries_[value].load(std::memory_order_relaxed);
    }

    struct ReplacementGeometry {
        uint32_t resident_count;
        uint32_t bits_per_entry;
        size_t heap_bytes;
        size_t block_bytes;
        size_t handle_bytes;
        size_t charged_bytes() const { return block_bytes + handle_bytes; }
    };

    static ReplacementGeometry StagedSingleReplacement(
        TRLMap& map, uint64_t hash, uint16_t value) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto* migration = map.layout_->levels.at(0).migration;
        if (migration == nullptr || !migration->lazy_regeneration_widen)
            throw std::runtime_error("replacement fixture has no staged namespace");
        uint32_t level_index = 0;
        const uint64_t slot = map.GlobalSlotForHashAndValueWithLevels(
            hash, value, migration->staging_levels, &level_index, nullptr);
        const auto& level = migration->staging_levels[level_index];
        const uint64_t index = TrlSlotChunkIndex(slot);
        TRLMap::LockLevelChunk(level, index);
        const Chunk* chunk = TRLMap::LoadLevelChunk(level, index);
        const uint32_t count = chunk == nullptr ? 0 : chunk->elementCount;
        TRLMap::UnlockLevelChunk(level, index);
        if (count == 0)
            throw std::runtime_error("replacement fixture has no resident child");
        // Match HeapAllocationSize(newCount, bpe): entry capacity rounded to
        // four, packed bytes rounded to 16, then the actual allocator class
        // and handle charge. Read the migrated BPE; old geometry is not valid.
        const size_t capacity = (size_t{count} + 1u + 3u) & ~size_t{3};
        const size_t packed = (capacity * level.bitsPerEntry + 7u) / 8u;
        const size_t heap = (packed + 15u) & ~size_t{15};
        return {count, level.bitsPerEntry, heap,
                TrlEntriesRequestBlockSize(heap), TrlEntriesHandleSlotBytes()};
    }

    using PhysicalImage = std::vector<std::vector<uint8_t>>;
    static PhysicalImage Snapshot(TRLMap& map) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        PhysicalImage result;
        auto capture = [&](const TRLMap::LevelState& level) {
            result.push_back({level.cfg.bitSpacePower, level.cfg.lookaheadBits,
                              level.cfg.valueBits, level.cfg.alt_width,
                              static_cast<uint8_t>(level.cfg.alt_width_active)});
            result.push_back(level.value_widths);
            for (uint64_t local = 0; local < level.chunkCount; ++local) {
                const uint64_t index = level.baseChunk + local;
                TRLMap::LockLevelChunk(level, index);
                try {
                    const Chunk* chunk = TRLMap::LoadLevelChunk(level, index);
                    const uint32_t count = chunk == nullptr ? 0 : chunk->elementCount;
                    const size_t bytes = (((size_t{count} + 3u) & ~size_t{3}) *
                                          level.bitsPerEntry + 7u) / 8u;
                    // Compare logical packed bytes, not scalar allocator
                    // growth slack. Empty detached/attached chunks are equal.
                    auto& image = result.emplace_back(4u + kTrlChunkBitmapBytes + bytes, 0);
                    for (unsigned byte = 0; byte < 4; ++byte)
                        image[byte] = static_cast<uint8_t>(count >> (8u * byte));
                    if (chunk != nullptr) {
                        std::copy(chunk->bitmap.begin(), chunk->bitmap.end(), image.begin() + 4u);
                        if (bytes != 0 && chunk->entries_handle != 0) {
                            const auto handle = TrlEntriesRuntimeHandle(chunk->entries_handle);
                            const auto* data = static_cast<const uint8_t*>(rinne_pin_and_translate_v14(handle));
                            std::memcpy(image.data() + 4u + kTrlChunkBitmapBytes, data, bytes);
                            rinne_release_v14(handle);
                        }
                    }
                } catch (...) {
                    TRLMap::UnlockLevelChunk(level, index);
                    throw;
                }
                TRLMap::UnlockLevelChunk(level, index);
            }
        };
        for (const auto& level : map.layout_->levels) capture(level);
        for (size_t li = 0; li < map.layout_->levels.size(); ++li)
            if (const auto* migration = map.layout_->levels[li].migration)
                capture(migration->staging_levels[li]);
        return result;
    }
};

}  // namespace axiom

namespace {

using Map = axiom::TRLMap;
using Access = axiom::TRLMapFlushLazyBatchTestAccess;
constexpr uint16_t kResident = 37;
constexpr uint16_t kNarrow = 38;
constexpr uint16_t kIncoming = 40;
constexpr uint64_t kPopulation = 65536;
constexpr uint32_t kKnown = 24;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Map::LevelConfig Config(unsigned promoted) {
    Map::LevelConfig config;
    const auto target = Map::MemoryOptimalBitSpacePower(kPopulation, kKnown);
    Require(target >= 12u + promoted && target < kKnown, "fixture needs four old parents");
    config.bitSpacePower = target - promoted;
    config.lookaheadBits = kKnown - config.bitSpacePower;
    config.valueMin = kResident;
    config.valueMax = kIncoming;
    config.valueBits = 2;
    return config;
}

uint64_t Hash(const Map::LevelConfig& config, size_t parent, uint64_t slot,
              unsigned prefix, unsigned promoted, uint64_t suffix) {
    const unsigned tail = 64u - config.bitSpacePower - promoted;
    return ((parent * axiom::kTrlSlotsPerChunk + slot) << (64u - config.bitSpacePower)) |
        (uint64_t{prefix} << tail) | (suffix & ((UINT64_C(1) << tail) - 1u));
}

std::vector<uint64_t> Batch(const Map::LevelConfig& config,
                          const std::vector<size_t>& parents,
                          unsigned promoted, unsigned repetitions, uint64_t seed) {
    std::mt19937_64 random(seed);
    std::vector<uint64_t> hashes;
    for (size_t parent : parents)
        for (uint64_t slot : {0u, 1u, 3u, 17u, 63u, 64u, 127u, 128u,
                              255u, 256u, 511u, 512u, 700u, 1022u, 1023u})
            for (unsigned i = 0; i < repetitions; ++i) {
                const auto hash = Hash(config, parent, slot,
                    i % (1u << promoted), promoted, random());
                hashes.push_back(hash);
                if (i % 5u == 0) hashes.push_back(hash);
            }
    std::shuffle(hashes.begin(), hashes.end(), random);
    return hashes;
}

uint64_t Begin(Map& map, unsigned promoted, unsigned old_bsp) {
    uint64_t token = 0;
    Require(map.PrepareLevelForActiveIncoming(0, kPopulation, kKnown, &token) ==
                Map::RegenerationCapacityResult::kReady && token != 0,
            "fixture did not open held active-incoming migration");
    Require(map.GetLevelLayout()[0].cfg.bitSpacePower == old_bsp + promoted,
            "fixture migration promoted wrong number of bits");
    return token;
}

void Settle(Map& map, uint64_t token) {
    Require(map.ReleaseActiveIncomingMigration(0, token) &&
                map.SettleReleasedMigrationForSource(0), "migration did not settle");
    const auto memory = map.GetMemoryBreakdown();
    Require(!memory.migrating && memory.staging_entries == 0 &&
                memory.duplicate_entries == 0 &&
                memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes,
            "settled migration retained duplicate storage or exceeded its drain cap");
}

void CheckRoutes(Map& map, const std::vector<uint64_t>& hashes, uint16_t value) {
    for (uint64_t hash : hashes) {
        const auto values = map.GetByHash(hash);
        Require(std::find(values.begin(), values.end(), value) != values.end(),
                "ordinary batch lost a readable old or new witness");
    }
}

void CheckCount(Map& map, uint64_t count) {
    auto freeze = map.AcquireSweepWidthFreeze();
    Require(map.GetLevelPackedEntryCount(0) == count &&
                map.CountPackedEntriesForValuesWidthFrozen({37, 38, 39, 40}) == count,
            "ordinary lazy batch changed physical multiplicity");
}

void CheckMixed(unsigned promoted, bool entirely_redirected) {
    const auto config = Config(promoted);
    Map candidate(std::vector<Map::LevelConfig>{config});
    Map reference(std::vector<Map::LevelConfig>{config});
    const auto residents = Batch(config, {0, 1, 2, 3}, promoted, 17, 0x5245534944454e54);
    const auto narrow = Batch(config, {0, 2, 3}, promoted, 7, 0x4e4152524f575649);
    for (auto* map : {&candidate, &reference}) {
        map->SetInsertDeltaCap(0);
        map->NotifyBucketCreatedCapped(kNarrow, config.bitSpacePower + promoted);
        auto copy = residents;
        map->PutHashBatch(copy.data(), copy.size(), kResident);
        copy = narrow;
        map->PutHashBatch(copy.data(), copy.size(), kNarrow);
    }
    const auto candidate_token = Begin(candidate, promoted, config.bitSpacePower);
    const auto reference_token = Begin(reference, promoted, config.bitSpacePower);
    for (auto* map : {&candidate, &reference}) {
        Require(Access::MigrateParent(*map, 0) && Access::MigrateParent(*map, 2),
                "fixture did not migrate the selected parents");
        const auto authority = Access::Authority(*map);
        Require(authority.size() >= 4 && authority[0] == 0 && authority[1] == 1 &&
                    authority[2] == 0 && authority[3] == 1,
                "fixture is not genuinely mixed old/staged authority");
    }
    Require(Access::Snapshot(candidate) == Access::Snapshot(reference), "unequal fixture setup");
    uint64_t total = residents.size() + narrow.size();
    uint64_t incoming_total = 0;
    const auto initial_authority = Access::Authority(candidate);
    for (unsigned pass = 0; pass < 2; ++pass) {
        const auto incoming = Batch(config, entirely_redirected
            ? std::vector<size_t>{0, 2} : std::vector<size_t>{0, 1, 2, 3},
            promoted, 23 + pass, 0x494e434f4d494e47 + pass);
        auto copy = incoming;
        const auto observations = Access::Observations(candidate);
        if (pass == 0) {
            // The private implementation is exactly the public wrapper's
            // kernel; its stack-only diagnostics prove this is not merely
            // another successful run through deferred scalar insertion.
            const auto stats = Access::Section(candidate, incoming, kIncoming);
            const size_t staged_count = entirely_redirected
                ? incoming.size() : incoming.size() / 2;
            Require(stats.dense_records == staged_count &&
                        stats.dense_chunks >= (2u << promoted) &&
                        stats.legacy_deferred_records == 0 &&
                        stats.budget_refused_records == 0 &&
                        stats.max_replacement_bytes != 0 &&
                        stats.max_replacement_bytes <= stats.max_credit_bytes,
                    "eligible ordinary staging batch missed its funded dense path");
        } else {
            candidate.PutHashBatch(copy.data(), copy.size(), kIncoming);
        }
        Access::Scalar(reference, incoming, kIncoming);
        total += incoming.size();
        incoming_total += incoming.size();
        Require(Access::Observations(candidate) == observations + incoming.size() &&
                    Access::ValueEntries(candidate, kIncoming) == incoming_total,
                "redirected batch repeated or omitted public accounting");
        Require(Access::Authority(candidate) == initial_authority,
                "ordinary flush eagerly migrated an untouched parent");
        CheckCount(candidate, total);
        CheckCount(reference, total);
        CheckRoutes(candidate, residents, kResident);
        CheckRoutes(candidate, narrow, kNarrow);
        CheckRoutes(candidate, incoming, kIncoming);
        Require(Access::Snapshot(candidate) == Access::Snapshot(reference),
                "mixed-authority ordinary batch differs from scalar packed bytes");
    }
    Settle(candidate, candidate_token);
    Settle(reference, reference_token);
    CheckCount(candidate, total);
    Require(Access::Snapshot(candidate) == Access::Snapshot(reference),
            "settled ordinary batch differs from scalar packed bytes");
    const auto actual = candidate.GetMemoryBreakdown();
    const auto expected = reference.GetMemoryBreakdown();
    Require(actual.chunk_segment_allocation_bytes == expected.chunk_segment_allocation_bytes &&
                actual.migration_authority_allocation_bytes == expected.migration_authority_allocation_bytes &&
                actual.migration_retirement_allocation_bytes == expected.migration_retirement_allocation_bytes,
            "ordinary dense redirect changed routing allocation structure");
}

void CheckSectionCredit(bool sparse_first, bool fund_sparse_parent) {
    constexpr unsigned promoted = 2;
    const auto config = Config(promoted);
    Map candidate(std::vector<Map::LevelConfig>{config});
    Map reference(std::vector<Map::LevelConfig>{config});
    const size_t funded_parent = sparse_first ? 2 : 0;
    const size_t sparse_parent = sparse_first ? 0 : 2;
    auto residents = Batch(config, {funded_parent}, promoted, 37, 0x4255444745545245);
    // At the actual staged 5 BPE, 1024 repetitions need only a 7064-byte
    // replacement, which fits the 7688-byte section credit. Doubling leaves
    // 22122 residents in the selected child: even its unrounded 13828 packed
    // bytes exceed the credit. Assert the allocator-rounded geometry below.
    const auto sparse_residents = Batch(config, {sparse_parent}, promoted,
        fund_sparse_parent ? 37 : 2048, 0x5350415253455245);
    residents.insert(residents.end(), sparse_residents.begin(), sparse_residents.end());
    for (auto* map : {&candidate, &reference}) {
        map->SetInsertDeltaCap(0);
        auto copy = residents;
        map->PutHashBatch(copy.data(), copy.size(), kResident);
    }
    const auto candidate_token = Begin(candidate, promoted, config.bitSpacePower);
    const auto reference_token = Begin(reference, promoted, config.bitSpacePower);
    for (auto* map : {&candidate, &reference})
        Require(Access::MigrateParent(*map, 0) && Access::MigrateParent(*map, 2),
                "fallback fixture did not migrate both parents");
    const auto authority = Access::Authority(candidate);
    auto incoming = Batch(config, {funded_parent}, promoted, 53, 0x46554e444544494e);
    const size_t funded_count = incoming.size();
    const uint64_t sparse_hash =
        Hash(config, sparse_parent, 17, 0, promoted, 0x74696e79);
    incoming.push_back(sparse_hash);
    const auto replacement = Access::StagedSingleReplacement(
        candidate, sparse_hash, kIncoming);
    const size_t section_credit = incoming.size() * sizeof(uint64_t);
    const auto stats = Access::Section(candidate, incoming, kIncoming);
    Access::Scalar(reference, incoming, kIncoming);
    // A single newcomer cannot fund its resident child's replacement alone.
    // The shared section allowance can: verify sparse-first no longer poisons
    // the later dense groups, and sparse-last also uses that same credit.
    // With a much heavier resident child even the whole section cannot pay;
    // retain both genuine refusal cases, including the no-replay dense prefix
    // and the rule that deferred backing precludes every later replacement.
    const size_t dense_expected = fund_sparse_parent ? incoming.size()
        : sparse_first ? 0 : funded_count;
    const size_t deferred_expected = fund_sparse_parent ? 0
        : sparse_first ? incoming.size() : 1;
    const bool geometry_matches = replacement.charged_bytes() > sizeof(uint64_t) &&
        (fund_sparse_parent ? replacement.charged_bytes() <= section_credit
                            : replacement.charged_bytes() > section_credit);
    const bool stats_match =
        stats.budget_refused_records == (fund_sparse_parent ? 0u : 1u) &&
                stats.dense_records == dense_expected &&
                stats.legacy_deferred_records == deferred_expected &&
                stats.max_replacement_bytes <= stats.max_credit_bytes &&
                stats.max_credit_bytes <= incoming.size() * sizeof(uint64_t) &&
                (dense_expected == 0 || stats.max_credit_bytes ==
                    incoming.size() * sizeof(uint64_t));
    if (!geometry_matches || !stats_match) {
        std::cerr << "section-credit fixture sparse_first=" << sparse_first
                  << " fund_sparse=" << fund_sparse_parent
                  << " old_bsp=" << unsigned(config.bitSpacePower)
                  << " staged_bpe=" << replacement.bits_per_entry
                  << " child_residents=" << replacement.resident_count
                  << " heap_bytes=" << replacement.heap_bytes
                  << " block_bytes=" << replacement.block_bytes
                  << " handle_bytes=" << replacement.handle_bytes
                  << " replacement_bytes=" << replacement.charged_bytes()
                  << " incoming=" << incoming.size()
                  << " section_credit=" << section_credit
                  << " dense_chunks=" << stats.dense_chunks
                  << " dense_records=" << stats.dense_records
                  << " expected_dense=" << dense_expected
                  << " refused_records=" << stats.budget_refused_records
                  << " deferred_records=" << stats.legacy_deferred_records
                  << " expected_deferred=" << deferred_expected
                  << " max_replacement=" << stats.max_replacement_bytes
                  << " max_credit=" << stats.max_credit_bytes << '\n';
    }
    Require(geometry_matches, "section-credit fixture does not straddle the actual allocation boundary");
    Require(stats_match,
            "ordinary redirect violated its section funding/fallback boundary");
    Require(Access::Authority(candidate) == authority,
            "budget fallback migrated an untouched parent");
    const size_t total = residents.size() + incoming.size();
    CheckCount(candidate, total);
    CheckCount(reference, total);
    Require(Access::ValueEntries(candidate, kIncoming) == incoming.size() &&
                Access::Observations(candidate) == total,
            "partial dense fallback repeated a completed prefix");
    Require(Access::Snapshot(candidate) == Access::Snapshot(reference),
            "funded/refused mixed insertion differs from scalar packed bytes");
    CheckRoutes(candidate, residents, kResident);
    CheckRoutes(candidate, incoming, kIncoming);
    Settle(candidate, candidate_token);
    Settle(reference, reference_token);
    CheckCount(candidate, total);
    Require(Access::Snapshot(candidate) == Access::Snapshot(reference),
            "settled funding fallback differs from scalar packed bytes");
}

void CheckConcurrentFlip() {
    constexpr unsigned promoted = 2;
    const auto config = Config(promoted);
    Map map(std::vector<Map::LevelConfig>{config});
    map.SetInsertDeltaCap(0);
    const auto residents = Batch(config, {0, 1, 2, 3}, promoted, 17, 0x5241434552455349);
    auto copy = residents;
    map.PutHashBatch(copy.data(), copy.size(), kResident);
    const auto token = Begin(map, promoted, config.bitSpacePower);
    Require(Access::MigrateParent(map, 0), "concurrent fixture lacks a staged parent");
    std::array<std::vector<uint64_t>, 2> incoming{
        Batch(config, {0, 1}, promoted, 31, 0x524143454c414e30),
        Batch(config, {1, 2}, promoted, 29, 0x524143454c414e31)};
    std::atomic<bool> start{false}, stop{false}, okay{true};
    std::atomic<size_t> checks{0};
    std::thread reader([&] {
        size_t next = 0;
        try {
            while (!stop.load(std::memory_order_acquire)) {
                const auto values = map.GetByHash(residents[next++ % residents.size()]);
                if (std::find(values.begin(), values.end(), kResident) == values.end())
                    okay.store(false, std::memory_order_release);
                checks.fetch_add(1, std::memory_order_relaxed);
            }
        } catch (...) { okay.store(false, std::memory_order_release); }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (checks.load(std::memory_order_relaxed) < 16 &&
           std::chrono::steady_clock::now() < deadline && okay.load())
        std::this_thread::yield();
    if (checks.load() < 16 || !okay.load()) {
        stop.store(true, std::memory_order_release);
        reader.join();
        throw std::runtime_error("concurrent fixture reader failed to start");
    }
    std::array<std::thread, 2> writers;
    for (size_t lane = 0; lane < writers.size(); ++lane)
        writers[lane] = std::thread([&, lane] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            try {
                auto batch = incoming[lane];
                map.PutHashBatch(batch.data(), batch.size(), kIncoming);
            } catch (...) { okay.store(false, std::memory_order_release); }
        });
    std::thread migrator([&] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        try { Access::MigrateParent(map, 1); }
        catch (...) { okay.store(false, std::memory_order_release); }
    });
    start.store(true, std::memory_order_release);
    for (auto& writer : writers) writer.join();
    migrator.join();
    stop.store(true, std::memory_order_release);
    reader.join();
    Require(okay.load(), "concurrent ordinary insert/parent flip lost a resident route");
    const auto authority = Access::Authority(map);
    Require(authority[0] == 0 && authority[1] == 0 && authority[2] == 1 &&
                authority[3] == 1, "ordinary writers changed unrelated parent authority");
    const uint64_t new_count = incoming[0].size() + incoming[1].size();
    CheckCount(map, residents.size() + new_count);
    Require(Access::ValueEntries(map, kIncoming) == new_count &&
                Access::Observations(map) == residents.size() + new_count,
            "concurrent redirected inserts changed once-only accounting");
    CheckRoutes(map, residents, kResident);
    for (const auto& batch : incoming) CheckRoutes(map, batch, kIncoming);
    Settle(map, token);
    CheckCount(map, residents.size() + new_count);
    CheckRoutes(map, residents, kResident);
    for (const auto& batch : incoming) CheckRoutes(map, batch, kIncoming);
}

}  // namespace

int main() {
    try {
        for (unsigned promoted : {1u, 2u})
            for (bool redirected : {false, true}) CheckMixed(promoted, redirected);
        for (bool sparse_first : {false, true})
            for (bool fund_sparse : {false, true})
                CheckSectionCredit(sparse_first, fund_sparse);
        CheckConcurrentFlip();
        std::cout << "ordinary lazy flush batch checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
