#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {

struct TRLMapInPlaceInsertTestAccess {
    struct State { TrlEntriesHandle handle; uint32_t count; size_t capacity; };
    static std::vector<State> Snapshot(TRLMap& map) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& level = map.layout_->levels.at(0);
        if (map.layout_->mig != nullptr) throw std::runtime_error("unexpected fixture migration");
        std::vector<State> result;
        for (uint64_t local = 0; local < level.chunkCount; ++local) {
            const auto index = level.baseChunk + local;
            TRLMap::LockLevelChunk(level, index);
            const Chunk* chunk = TRLMap::LoadLevelChunk(level, index);
            const State state = chunk == nullptr ? State{0, 0, 0} :
                State{chunk->entries_handle, chunk->elementCount, TrlChunkEntriesCapacity(*chunk)};
            TRLMap::UnlockLevelChunk(level, index);
            result.push_back(state);
        }
        return result;
    }
    static void Hold(TRLMap& map, uint64_t local,
                     std::promise<void>& acquired, std::shared_future<void> release) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& level = map.layout_->levels.at(0);
        const auto index = level.baseChunk + local;
        TRLMap::LockLevelChunk(level, index);
        acquired.set_value();
        release.wait();
        TRLMap::UnlockLevelChunk(level, index);
    }
};
}  // namespace axiom

namespace {
using Map = axiom::TRLMap;
using Access = axiom::TRLMapInPlaceInsertTestAccess;
using namespace std::chrono_literals;

void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

size_t Heap(uint32_t count, unsigned bpe) {
    const size_t rounded = (size_t{count == 0 ? 4u : count} + 3u) & ~size_t{3};
    return (((rounded * bpe + 7u) / 8u) + 15u) & ~size_t{15};
}

std::vector<uint8_t> Capture(Map& map, uint64_t chunk) {
    std::vector<uint8_t> image(map.GetSerializedChunkSize(chunk));
    if (!image.empty())
        Require(map.SerializeChunk(chunk, image.data(), image.size()) == image.size(),
                "cannot serialize chunk");
    return image;
}

void CheckSame(Map& actual, Map& reference) {
    const auto a = actual.GetLevelLayout().at(0);
    const auto b = reference.GetLevelLayout().at(0);
    Require(a.cfg.bitSpacePower == b.cfg.bitSpacePower && a.bitsPerEntry == b.bitsPerEntry &&
            a.chunkCount == b.chunkCount, "geometry differs");
    for (uint64_t local = 0; local < a.chunkCount; ++local)
        Require(Capture(actual, a.baseChunk + local) == Capture(reference, b.baseChunk + local),
                "complete checkpoint bytes or read padding differ");
    const auto am = actual.GetMemoryBreakdown(), bm = reference.GetMemoryBreakdown();
    Require(am.entries == bm.entries && am.buffer_cap_bytes == bm.buffer_cap_bytes &&
            am.buffer_used_bytes == bm.buffer_used_bytes && am.table_bytes == bm.table_bytes &&
            am.lock_bytes == bm.lock_bytes, "steady packed memory differs");
}

struct Item { uint64_t hash; uint8_t action; };

uint64_t Apply(Map& actual, Map& reference, std::vector<Item> items,
               uint16_t value, bool append = false) {
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.hash < b.hash;
    });
    const auto level = actual.GetLevelLayout().at(0);
    const auto before = Access::Snapshot(actual);
    std::vector<size_t> added(before.size());
    std::vector<uint64_t> hashes, selected;
    std::vector<uint8_t> actions;
    for (const auto& item : items) {
        hashes.push_back(item.hash);
        actions.push_back(item.action);
        if (item.action != 0) continue;
        selected.push_back(item.hash);
        ++added.at((item.hash >> (64 - level.cfg.bitSpacePower)) / axiom::kTrlSlotsPerChunk);
    }
    auto old_path_input = selected;
    reference.PutHashBatch(old_path_input.data(), old_path_input.size(), value,
                           std::string(), false, append);
    Map::PublishedChunkLockStats stats;
    {
        auto freeze = actual.AcquireSweepWidthFreeze();
        actual.PutPublishedHashBatchWidthFrozen(hashes.data(), actions.data(), hashes.size(),
            selected.size(), value, append, &stats);
    }
    const auto after = Access::Snapshot(actual);
    uint64_t eligible = 0, avoided = 0, allocated = 0, streamed = 0;
    for (size_t i = 0; i < before.size(); ++i) {
        if (added[i] == 0) {
            Require(after[i].handle == before[i].handle && after[i].count == before[i].count &&
                    after[i].capacity == before[i].capacity, "untouched chunk changed");
            continue;
        }
        const size_t heap = Heap(before[i].count + static_cast<uint32_t>(added[i]), level.bitsPerEntry);
        const size_t capacity = axiom::TrlEntriesRequestBlockSize(heap);
        const bool reuse = !append && level.bitsPerEntry <= 64 && before[i].handle != 0 &&
                           before[i].capacity == capacity;
        Require(after[i].count == before[i].count + added[i] && after[i].capacity == capacity,
                "insertion changed exact result allocation class");
        Require((after[i].handle == before[i].handle) == reuse,
                "same-class reuse eligibility/handle identity differs");
        if (reuse) { ++eligible; avoided += heap; }
        else {
            allocated += heap;
            streamed += !append && level.bitsPerEntry <= 64;
        }
    }
    Require(stats.inplace_chunks == eligible && stats.inplace_allocation_bytes_avoided == avoided &&
            stats.allocated_bytes == allocated && stats.stream_chunks == streamed,
            "actual allocation/stream work counters differ");
    CheckSame(actual, reference);
    for (uint64_t hash : selected) {
        const auto candidates = actual.GetByHash(hash);
        Require(std::find(candidates.begin(), candidates.end(), value) != candidates.end(),
                "new witness missing");
        Require(candidates == reference.GetByHash(hash), "candidate order/multiplicity differs");
    }
    return eligible;
}

Map::LevelConfig Config(unsigned bpe) {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = 11;
    cfg.lookaheadBits = bpe >= 63 ? 52 : bpe - 3;
    cfg.valueBits = bpe - 1 - cfg.lookaheadBits;
    cfg.valueMin = 37; cfg.valueMax = 40;
    return cfg;
}

std::vector<Item> Inputs(std::mt19937_64& rng, size_t per_chunk, unsigned mode) {
    std::vector<Item> result;
    for (uint64_t chunk = 0; chunk < 2; ++chunk) {
        for (size_t i = 0; i < per_chunk; ++i) {
            const uint64_t slot = chunk * 1024 + (mode == 1 ? 0 : mode == 2 ? 1023 : rng() % 1024);
            const uint64_t hash = (slot << 53) | (rng() & ((UINT64_C(1) << 53) - 1));
            const uint8_t action = static_cast<uint8_t>(mode == 3 && i % 3 != 0 ? 1 + i % 2 : 0);
            result.push_back({hash, action});
            if (mode == 4 && i % 3 == 0) result.push_back({hash, 0});
        }
    }
    return result;
}

uint64_t CheckGeometry(unsigned bpe) {
    const auto config = Config(bpe);
    Map actual(std::vector<Map::LevelConfig>{config});
    Map reference(std::vector<Map::LevelConfig>{config});
    for (auto* map : {&actual, &reference}) {
        map->SetInsertDeltaCap(0);
        map->NotifyBucketCreatedCapped(38, config.bitSpacePower + config.lookaheadBits / 2);
    }
    std::mt19937_64 rng(0x411ab0 + bpe);
    uint64_t reused = 0;
    reused += Apply(actual, reference, Inputs(rng, 217, 0), 37);
    for (size_t count : {1u, 2u, 3u, 7u, 31u, 131u})
        for (unsigned repeat = 0; repeat < 5; ++repeat)
            reused += Apply(actual, reference, Inputs(rng, count, repeat),
                            static_cast<uint16_t>(37u + repeat % 4));

    // Exclude all rows: no observation, mutation, bitmap write or allocation.
    auto filtered = Inputs(rng, 17, 0);
    for (auto& item : filtered) item.action = 2;
    Require(Apply(actual, reference, filtered, 39) == 0, "filtered group reused storage");
    Require(actual.BeginValueWidthRefresh(38) && reference.BeginValueWidthRefresh(38),
            "cannot establish mixed-width append epoch");
    Require(Apply(actual, reference, Inputs(rng, 3, 0), 38, true) == 0 &&
            Apply(actual, reference, Inputs(rng, 1, 3), 38, true) == 0,
            "append incorrectly used prepend kernel");
    for (size_t probe = 0; probe < 2000; ++probe) {
        const uint64_t hash = rng();
        Require(actual.GetByHash(hash) == reference.GetByHash(hash),
                "negative-query FPR/multiplicity changed");
    }
    Require(bpe > 64 ? reused == 0 : reused != 0,
            "fixture did not exercise expected reuse/fallback");
    return reused;
}

void CheckShrinkFallback() {
    const auto config = Config(17);
    Map actual(std::vector<Map::LevelConfig>{config});
    Map reference(std::vector<Map::LevelConfig>{config});
    actual.SetInsertDeltaCap(0); reference.SetInsertDeltaCap(0);
    std::mt19937_64 rng(0xc10);
    const auto initial = Inputs(rng, 700, 0);
    (void)Apply(actual, reference, initial, 37);
    std::vector<uint64_t> remove;
    for (size_t i = 0; i < 100; ++i) {
        remove.push_back(initial[i].hash);
        remove.push_back(initial[700 + i].hash);
    }
    // Point removal deliberately uses the ordinary half-capacity hysteresis.
    // Incremental batch removal shrinks exactly and cannot create this case.
    for (uint64_t hash : remove) {
        actual.RemoveRoutesByHash(hash, {37});
        reference.RemoveRoutesByHash(hash, {37});
    }
    CheckSame(actual, reference);
    const auto before = Access::Snapshot(actual);
    bool has_excess = false;
    for (const auto& state : before)
        has_excess |= axiom::TrlEntriesRequestBlockSize(Heap(state.count + 1u, 17)) < state.capacity;
    Require(has_excess, "removal did not leave the intended hysteresis capacity");
    Require(Apply(actual, reference, Inputs(rng, 1, 0), 39) == 0,
            "oversized old allocation was retained");
}

void CheckIndependentChunks(bool fresh_payload) {
    const auto config = Config(9);
    Map map(std::vector<Map::LevelConfig>{config});
    map.SetInsertDeltaCap(0);
    std::mt19937_64 rng(0xd10);
    const auto seed = Inputs(rng, 3, 0);
    std::vector<uint64_t> residents;
    for (const auto& item : seed) residents.push_back(item.hash);
    map.PutHashBatch(residents.data(), residents.size(), 37);
    const auto before = Access::Snapshot(map);
    std::promise<void> acquired, release, reader_entered;
    auto held = acquired.get_future();
    const auto release_signal = release.get_future().share();
    auto entering = reader_entered.get_future();
    // Declare every future before the release guard: even a launch/assertion
    // exception opens the held lock before an async future destructor joins.
    std::future<void> holder, other, same_reader;
    struct ReleaseGuard {
        std::promise<void>& signal;
        bool done = false;
        void Open() { if (!done) { signal.set_value(); done = true; } }
        ~ReleaseGuard() { Open(); }
    } guard{release};
    holder = std::async(std::launch::async, [&] {
        Access::Hold(map, 0, acquired, release_signal);
    });
    Require(held.wait_for(5s) == std::future_status::ready, "could not hold chunk");
    const std::vector<uint64_t> hashes(fresh_payload ? 64 : 1,
                                      UINT64_C(0xc000123456789abc));
    other = std::async(std::launch::async, [&] {
        auto freeze = map.AcquireSweepWidthFreeze();
        Map::PublishedChunkLockStats stats;
        map.PutPublishedHashBatchWidthFrozen(hashes.data(), nullptr, hashes.size(),
                                             hashes.size(), 39, false, &stats);
        if (fresh_payload)
            Require(stats.inplace_chunks == 0 && stats.allocated_bytes != 0 &&
                    stats.stream_chunks == 1 &&
                    stats.result_entries_written == before[1].count + hashes.size(),
                    "independent chunk did not execute dense stream kernel");
        else
            Require(stats.inplace_chunks == 1 && stats.allocated_bytes == 0 &&
                    stats.stream_chunks == 0,
                    "independent chunk did not execute real in-place kernel");
        const auto candidates = map.GetByHash(hashes.front());
        Require(std::find(candidates.begin(), candidates.end(), 39) != candidates.end(),
                "independent chunk not published while peer held");
    });
    same_reader = std::async(std::launch::async, [&] {
        reader_entered.set_value();
        const auto candidates = map.GetByHash(seed.front().hash);
        Require(std::find(candidates.begin(), candidates.end(), 37) != candidates.end(),
                "held chunk lost resident route");
    });
    Require(entering.wait_for(5s) == std::future_status::ready, "reader did not enter");
    Require(other.wait_for(5s) == std::future_status::ready,
            "unrelated chunk convoyed behind held chunk");
    other.get();
    Require(same_reader.wait_for(20ms) == std::future_status::timeout,
            "reader bypassed physical chunk lock");
    guard.Open();
    holder.get(); same_reader.get();
    const auto after = Access::Snapshot(map);
    Require(after[0].handle == before[0].handle && after[0].count == before[0].count &&
            (after[1].handle != before[1].handle) == fresh_payload &&
            after[1].count == before[1].count + hashes.size(),
            "independent operation changed handle or unrelated chunk");
}

}  // namespace

int main() {
    try {
        uint64_t reused = 0;
        for (unsigned bpe : {4u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u, 33u, 63u, 64u, 65u})
            reused += CheckGeometry(bpe);
        CheckShrinkFallback();
        CheckIndependentChunks(false);
        CheckIndependentChunks(true);
        std::cout << "TRL in-place insert: " << reused
                  << " verified same-class handle reuses; exact checkpoint/FPR/memory, "
                     "shrink/wide/append fallback and held independent chunks "
                     "(in-place/dense stream) passed\n";
    } catch (const std::exception& error) {
        std::cerr << "TRL in-place insert failed: " << error.what() << '\n';
        return 1;
    }
}
