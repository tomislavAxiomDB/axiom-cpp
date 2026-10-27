#include "trl_map.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {
struct TRLMapPackedRetireTestAccess {
    struct State { TrlEntriesHandle handle; uint32_t count; size_t capacity; };
    static std::vector<State> Snapshot(TRLMap& map, size_t li) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& level = map.layout_->levels.at(li);
        if (level.migration != nullptr) throw std::runtime_error("unexpected fixture migration");
        std::vector<State> states;
        for (uint64_t local = 0; local < level.chunkCount; ++local) {
            const auto index = level.baseChunk + local;
            TRLMap::LockLevelChunk(level, index);
            const Chunk* chunk = TRLMap::LoadLevelChunk(level, index);
            states.push_back(chunk == nullptr ? State{0, 0, 0} :
                State{chunk->entries_handle, chunk->elementCount, TrlChunkEntriesCapacity(*chunk)});
            TRLMap::UnlockLevelChunk(level, index);
        }
        return states;
    }
    static void Hold(TRLMap& map, uint64_t local,
                     std::promise<void>& acquired, std::shared_future<void> release) {
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& level = map.layout_->levels.at(0);
        TRLMap::LockLevelChunk(level, level.baseChunk + local);
        acquired.set_value();
        release.wait();
        TRLMap::UnlockLevelChunk(level, level.baseChunk + local);
    }
};
}  // namespace axiom

namespace {
using Map = axiom::TRLMap;
using Access = axiom::TRLMapPackedRetireTestAccess;
using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;
constexpr size_t kHeader = 13;
constexpr size_t kPayload = kHeader + axiom::kTrlChunkBitmapBytes;
constexpr uint16_t kDestination = 32;

void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

// Independent scalar bit oracle: no production packed codec/compactor.
uint64_t Read(const uint8_t* data, size_t offset, unsigned width) {
    uint64_t value = 0;
    for (unsigned bit = 0; bit < width; ++bit)
        value |= uint64_t{(data[(offset + bit) / 8] >> ((offset + bit) % 8)) & 1u} << bit;
    return value;
}
void Write(uint8_t* data, size_t offset, uint64_t value, unsigned width) {
    for (unsigned bit = 0; bit < width; ++bit) {
        const auto mask = static_cast<uint8_t>(1u << ((offset + bit) % 8));
        auto& byte = data[(offset + bit) / 8];
        byte = static_cast<uint8_t>((byte & ~mask) | (((value >> bit) & 1u) ? mask : 0));
    }
}
size_t Heap(uint32_t count, unsigned bpe) {
    const size_t rounded = (size_t{count == 0 ? 4u : count} + 3u) & ~size_t{3};
    return (((rounded * bpe + 7u) / 8u) + 15u) & ~size_t{15};
}
Bytes Capture(Map& map, uint64_t chunk) {
    Bytes image(map.GetSerializedChunkSize(chunk));
    Require(!image.empty(), "fixture chunk was detached");
    Require(map.SerializeChunk(chunk, image.data(), image.size()) == image.size(),
            "cannot serialize fixture chunk");
    return image;
}
uint64_t Lookahead(uint64_t hash, const Map::LevelConfig& cfg) {
    return cfg.lookaheadBits == 0 ? 0 :
        (hash >> (64 - cfg.bitSpacePower - cfg.lookaheadBits)) &
        ((UINT64_C(1) << cfg.lookaheadBits) - 1);
}
uint64_t Slot(uint64_t hash, const Map::LevelConfig& cfg) {
    return hash >> (64 - cfg.bitSpacePower);
}

struct Record { uint64_t hash; Bytes mask; };

Bytes ExpectedChunk(const Bytes& old, const Map::LevelConfig& cfg, uint64_t local,
                    std::vector<Record>& requests, const std::vector<uint16_t>& values,
                    const std::array<uint8_t, 64>& widths) {
    const unsigned bpe = 1u + cfg.lookaheadBits + cfg.valueBits;
    const uint32_t old_count = static_cast<uint32_t>(Read(old.data(), 9 * 8, 32));
    Bytes result = old;  // Original compaction leaves non-output padding unchanged.
    uint32_t src = 0, dst = 0;
    for (uint32_t slot = 0; slot < axiom::kTrlSlotsPerChunk; ++slot) {
        if (Read(old.data() + kHeader, slot, 1) == 0) continue;
        const uint32_t begin = dst;
        bool last = false;
        do {
            Require(src < old_count, "oracle source underrun");
            const size_t bit = size_t{src++} * bpe;
            last = Read(old.data() + kPayload, bit, 1) != 0;
            const uint64_t la = Read(old.data() + kPayload, bit + 1, cfg.lookaheadBits);
            const uint64_t value_local = Read(old.data() + kPayload,
                bit + 1 + cfg.lookaheadBits, cfg.valueBits);
            const uint16_t value = static_cast<uint16_t>(cfg.valueMin + value_local);
            bool drop = false;
            for (auto& request : requests) {
                if (Slot(request.hash, cfg) != local * axiom::kTrlSlotsPerChunk + slot)
                    continue;
                const uint8_t width = widths.at(value);
                const uint64_t expected = Lookahead(request.hash, cfg) >>
                    (cfg.lookaheadBits - width);
                if (la != expected) continue;
                for (size_t vi = 0; vi < values.size(); ++vi) {
                    const uint8_t mask = static_cast<uint8_t>(1u << (vi % 8));
                    if (values[vi] != value || (request.mask[vi / 8] & mask) == 0) continue;
                    request.mask[vi / 8] &= static_cast<uint8_t>(~mask);
                    drop = true;
                    break;
                }
                if (drop) break;
            }
            if (drop) continue;
            const size_t output = size_t{dst++} * bpe;
            Write(result.data() + kPayload, output, 0, 1);
            Write(result.data() + kPayload, output + 1, la, cfg.lookaheadBits);
            Write(result.data() + kPayload, output + 1 + cfg.lookaheadBits,
                  value_local, cfg.valueBits);
        } while (!last);
        if (dst != begin) Write(result.data() + kPayload, size_t{dst - 1} * bpe, 1, 1);
        else Write(result.data() + kHeader, slot, 0, 1);
    }
    Require(src == old_count, "oracle source count differs");
    Write(result.data(), 9 * 8, dst, 32);
    const size_t bytes = (((size_t{dst} + 3u) & ~size_t{3}) * bpe + 7u) / 8u;
    result.resize(kPayload + bytes);
    return result;
}

std::vector<uint16_t> ExpectedCandidates(const Bytes& image, const Map::LevelConfig& cfg,
                                       uint64_t hash, const std::array<uint8_t, 64>& widths) {
    std::vector<uint16_t> result;
    const uint64_t wanted = Slot(hash, cfg) % axiom::kTrlSlotsPerChunk;
    const unsigned bpe = 1u + cfg.lookaheadBits + cfg.valueBits;
    uint32_t entry = 0;
    for (uint32_t slot = 0; slot <= wanted; ++slot) {
        if (Read(image.data() + kHeader, slot, 1) == 0) continue;
        bool last;
        do {
            const size_t bit = size_t{entry++} * bpe;
            last = Read(image.data() + kPayload, bit, 1) != 0;
            if (slot != wanted) continue;
            const uint64_t la = Read(image.data() + kPayload, bit + 1, cfg.lookaheadBits);
            const uint16_t value = static_cast<uint16_t>(cfg.valueMin +
                Read(image.data() + kPayload, bit + 1 + cfg.lookaheadBits, cfg.valueBits));
            if (la == (Lookahead(hash, cfg) >> (cfg.lookaheadBits - widths.at(value))))
                result.push_back(value);
        } while (!last);
    }
    return result;
}

Map::LevelConfig Config(unsigned bpe, uint16_t base) {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = 11;
    cfg.lookaheadBits = bpe <= 2 ? bpe - 1 : bpe >= 63 ? 52 : bpe - 3;
    cfg.valueBits = bpe - 1 - cfg.lookaheadBits;
    cfg.valueMin = base;
    cfg.valueMax = static_cast<uint16_t>(base + (cfg.valueBits == 0 ? 0 : 3));
    return cfg;
}

struct Totals { uint64_t same = 0, fresh = 0, empty = 0, avoided = 0, chunks = 0; };
Totals totals;

void CheckFixture(unsigned bpe, size_t input_count, bool no_shrink, bool leave_survivors) {
    auto source0 = Config(bpe, 0), source1 = Config(bpe, 8), destination = Config(bpe, kDestination);
    destination.valueBits = 0;
    destination.valueMax = kDestination;
    std::vector<Map::LevelConfig> configs{source0, source1, destination};
    Map actual(configs);
    actual.SetInsertDeltaCap(0);
    for (const auto& cfg : configs)
        for (uint16_t value = cfg.valueMin; value <= cfg.valueMax; ++value)
            actual.NotifyBucketCreatedCapped(value, cfg.bitSpacePower +
                (value == cfg.valueMin ? cfg.lookaheadBits / 2 : cfg.lookaheadBits));
    std::array<uint8_t, 64> widths{};
    for (const auto& cfg : configs)
        for (uint16_t value = cfg.valueMin; value <= cfg.valueMax; ++value)
            widths[value] = actual.GetValueWidth(value);

    const std::vector<uint16_t> base_values = source0.valueBits == 0
        ? std::vector<uint16_t>{0, 0, 8, 8}
        : std::vector<uint16_t>{0, 0, 1, 2, 8, 8, 9, 10};
    std::vector<uint16_t> values(input_count);
    for (size_t vi = 0; vi < input_count; ++vi) values[vi] = base_values[vi % base_values.size()];
    const size_t mask_bytes = (values.size() + 7u) / 8u;
    std::mt19937_64 random(0xc11000 + bpe * 131 + input_count);
    std::vector<Record> records;
    std::map<uint16_t, std::vector<uint64_t>> resident;
    for (uint64_t chunk = 0; chunk < 2; ++chunk) {
        for (size_t i = 0; i < 513; ++i) {
            // Dense collisions, edge slots and untouched intervals coexist.
            const uint64_t slot = chunk * 1024 + (i % 7 == 0 ? 0 : i % 11 == 0 ? 1023 : random() % 1024);
            uint64_t hash = (slot << 53) | (random() & ((UINT64_C(1) << 53) - 1));
            if (i != 0 && i % 13 == 0) hash = records.back().hash;
            Record record{hash, Bytes(mask_bytes)};
            for (size_t vi = 0; vi < values.size(); ++vi) {
                if (vi != i % values.size() && (i + vi * 7) % 11 != 0) continue;
                record.mask[vi / 8] |= static_cast<uint8_t>(1u << (vi % 8));
                resident[values[vi]].push_back(hash);
            }
            records.push_back(std::move(record));
        }
        if (leave_survivors)
            for (const auto& cfg : {source0, source1})
                for (uint64_t slot : {4u, 75u, 701u, 1023u})
                    resident[cfg.valueMax].push_back(((chunk * 1024 + slot) << 53) | 17u);
    }
    for (auto& [value, hashes] : resident)
        actual.PutHashBatch(hashes.data(), hashes.size(), value);

    std::array<std::vector<Record>, 4> frontiers;
    for (size_t i = 0; i < records.size(); ++i) {
        const size_t phase = i % 257 == 0 ? 0 : i % 31 == 0 ? 1 : i % 3 == 0 ? 2 : 3;
        frontiers[phase].push_back(records[i]);
    }
    size_t phase = 0;
    for (auto& requests : frontiers) {
        std::stable_sort(requests.begin(), requests.end(),
            [](const Record& a, const Record& b) { return a.hash < b.hash; });
        const auto layouts = actual.GetLevelLayout();
        std::array<std::vector<Access::State>, 2> before;
        std::array<std::vector<Bytes>, 2> expected;
        auto oracle_requests = requests;
        uint64_t expected_removed = 0, expected_same = 0, expected_fresh = 0, expected_allocated = 0;
        uint64_t expected_avoided = 0;
        for (size_t li = 0; li < 2; ++li) {
            before[li] = Access::Snapshot(actual, li);
            for (uint64_t chunk = 0; chunk < layouts[li].chunkCount; ++chunk) {
                auto image = ExpectedChunk(Capture(actual, layouts[li].baseChunk + chunk),
                    layouts[li].cfg, chunk, oracle_requests, values, widths);
                const uint32_t count = static_cast<uint32_t>(Read(image.data(), 9 * 8, 32));
                const auto& old = before[li].at(chunk);
                expected_removed += old.count - count;
                if (count != old.count && !no_shrink && bpe <= 64) {
                    if (count == 0) ++totals.empty;
                    else {
                        const size_t heap = Heap(count, bpe);
                        const size_t capacity = axiom::TrlEntriesRequestBlockSize(heap);
                        if (capacity == old.capacity) {
                            ++expected_same;
                            if (heap < old.capacity) expected_avoided += heap;
                        } else {
                            Require(capacity < old.capacity, "removal increased result class");
                            ++expected_fresh;
                            expected_allocated += heap;
                        }
                    }
                }
                expected[li].push_back(std::move(image));
            }
        }
        for (const auto& request : oracle_requests)
            for (uint8_t byte : request.mask) Require(byte == 0, "oracle left contributor unmatched");
        std::vector<uint64_t> hashes;
        Bytes masks;
        for (const auto& request : requests) {
            hashes.push_back(request.hash);
            masks.insert(masks.end(), request.mask.begin(), request.mask.end());
        }
        Map::PublishedRelocationStats stats;
        {
            auto freeze = actual.AcquireSweepWidthFreeze();
            stats = actual.RelocatePublishedHashBatchWidthFrozen(hashes.data(), masks.data(),
                hashes.size(), mask_bytes, kDestination, values, -1, true);
        }
        Require(stats.removed_routes == expected_removed && stats.source_routes == expected_removed &&
                stats.inserted_routes == requests.size(), "relocation counts differ");
        Require(stats.remove_locks.inplace_chunks == expected_same &&
                stats.remove_locks.stream_chunks == expected_fresh &&
                stats.remove_locks.inplace_allocation_bytes_avoided == expected_avoided,
                "retirement path/avoidance counts differ");
        if (bpe <= 64)
            Require(stats.remove_locks.allocated_bytes == expected_allocated, "allocation count differs");
        for (uint8_t byte : masks) Require(byte == 0, "retirement left contributor unmatched");
        totals.same += expected_same; totals.fresh += expected_fresh; totals.avoided += expected_avoided;
        for (size_t li = 0; li < 2; ++li) {
            const auto after = Access::Snapshot(actual, li);
            for (size_t chunk = 0; chunk < after.size(); ++chunk) {
                ++totals.chunks;
                const auto& old = before[li][chunk];
                const auto& now = after[chunk];
                Require(Capture(actual, layouts[li].baseChunk + chunk) == expected[li][chunk],
                        "exact packed checkpoint bytes/padding differ from scalar oracle");
                const size_t capacity = no_shrink ? old.capacity : now.count == 0 ? 0 :
                    axiom::TrlEntriesRequestBlockSize(Heap(now.count, bpe));
                Require(now.capacity == capacity, "steady allocation class differs");
                if (no_shrink || now.count == old.count ||
                    (bpe <= 64 && now.count != 0 && old.capacity == capacity) ||
                    (bpe > 64 && now.count != 0 && Heap(now.count, bpe) >= old.capacity))
                    Require(now.handle == old.handle, "same-class/untouched handle was replaced");
                else Require(now.handle != old.handle, "shrunk/empty chunk retained old handle");
            }
            for (unsigned probe = 0; probe < 96; ++probe) {
                const uint64_t hash = probe < requests.size() ? requests[probe].hash : random();
                const auto chunk = Slot(hash, layouts[li].cfg) / axiom::kTrlSlotsPerChunk;
                Require(actual.GetByHashInLevel(hash, li) ==
                    ExpectedCandidates(expected[li][chunk], layouts[li].cfg, hash, widths),
                    "candidate ordering/multiplicity/FPR differs from scalar oracle");
            }
        }
        if (bpe == 12 && input_count == 8 && !no_shrink && phase == 2) {
            Map restored(configs);
            restored.SetInsertDeltaCap(0);
            for (const auto& cfg : configs)
                for (uint16_t value = cfg.valueMin; value <= cfg.valueMax; ++value)
                    restored.NotifyBucketCreatedCapped(value, cfg.bitSpacePower +
                        (value == cfg.valueMin ? cfg.lookaheadBits / 2 : cfg.lookaheadBits));
            for (const auto& layout : layouts)
                for (uint64_t chunk = layout.baseChunk; chunk < layout.baseChunk + layout.chunkCount; ++chunk) {
                    const auto image = Capture(actual, chunk);
                    Require(restored.DeserializeChunk(chunk, image.data(), image.size()),
                            "retired checkpoint restore failed");
                    Require(Capture(restored, chunk) == image, "restored checkpoint bytes differ");
                }
            for (unsigned probe = 0; probe < 256; ++probe) {
                const uint64_t hash = probe < requests.size() ? requests[probe].hash : random();
                Require(restored.GetByHash(hash) == actual.GetByHash(hash),
                        "checkpoint restore changed routes/FPR/order");
            }
            const auto a = actual.GetMemoryBreakdown(), b = restored.GetMemoryBreakdown();
            Require(a.entries == b.entries && a.buffer_cap_bytes == b.buffer_cap_bytes &&
                    a.buffer_used_bytes == b.buffer_used_bytes, "restore changed packed memory");
        }
        ++phase;
    }
}

bool Contains(const std::vector<uint16_t>& candidates, uint16_t value) {
    return std::find(candidates.begin(), candidates.end(), value) != candidates.end();
}

void CheckIndependentChunks(bool fresh) {
    const auto source = Config(12, 0), destination = Config(12, kDestination);
    Map map(std::vector<Map::LevelConfig>{source, destination});
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreated(0); map.NotifyBucketCreated(kDestination);
    size_t residents = 600;
    // Select an allocator boundary by its public class function, not timing.
    while (axiom::TrlEntriesRequestBlockSize(Heap(residents, 12)) !=
               axiom::TrlEntriesRequestBlockSize(Heap(residents - 1, 12)) ||
           Heap(residents - 1, 12) >= axiom::TrlEntriesRequestBlockSize(Heap(residents, 12))) {
        Require(++residents < 2000, "no same-class redundant shrink fixture");
    }
    const size_t remove = fresh ? 128 : 1;
    std::array<std::vector<uint64_t>, 2> requests;
    std::vector<uint64_t> initial;
    for (uint64_t chunk = 0; chunk < 2; ++chunk)
        for (size_t i = 0; i < residents; ++i) {
            const uint64_t hash = (chunk << 63) | ((i % 1024) << 53) | (i << 20);
            initial.push_back(hash);
            if (i < remove) requests[chunk].push_back(hash);
        }
    map.PutHashBatch(initial.data(), initial.size(), 0);
    const auto before = Access::Snapshot(map, 0);
    std::promise<void> acquired, release, reader_entered;
    auto held = acquired.get_future();
    const auto release_signal = release.get_future().share();
    auto entering = reader_entered.get_future();
    std::future<void> holder, blocked, independent, reader;
    struct ReleaseGuard {
        std::promise<void>& signal;
        bool done = false;
        void Open() { if (!done) { signal.set_value(); done = true; } }
        ~ReleaseGuard() { Open(); }
    } guard{release};
    holder = std::async(std::launch::async, [&] { Access::Hold(map, 0, acquired, release_signal); });
    Require(held.wait_for(5s) == std::future_status::ready, "cannot hold source chunk");
    auto relocate = [&](size_t chunk) {
        auto hashes = requests[chunk];
        Bytes masks(hashes.size(), 1);
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data(), masks.data(), hashes.size(), 1, kDestination, {0}, -1, true);
        Require(stats.removed_routes == remove &&
                stats.remove_locks.stream_chunks == static_cast<uint64_t>(fresh) &&
                stats.remove_locks.inplace_chunks == static_cast<uint64_t>(!fresh),
                "held-operation test did not execute intended retirement path");
    };
    blocked = std::async(std::launch::async, [&] { relocate(0); });
    // A real publication predicate proves the blocked operation progressed to
    // source retirement. It cannot retire/free the held source chunk yet.
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!Contains(map.GetByHashInLevel(requests[0].front(), 1), kDestination)) {
        Require(std::chrono::steady_clock::now() < deadline, "blocked output never became readable");
        std::this_thread::yield();
    }
    Require(blocked.wait_for(0ms) == std::future_status::timeout,
            "source retirement bypassed held chunk");
    reader = std::async(std::launch::async, [&] {
        reader_entered.set_value();
        (void)map.GetByHashInLevel(requests[0].front(), 0);
    });
    independent = std::async(std::launch::async, [&] {
        relocate(1);
        Require(Contains(map.GetByHashInLevel(requests[1].front(), 1), kDestination),
                "independent output not readable");
    });
    Require(entering.wait_for(5s) == std::future_status::ready, "reader did not enter");
    Require(independent.wait_for(5s) == std::future_status::ready,
            "independent source chunk convoyed behind held peer");
    independent.get();
    Require(reader.wait_for(20ms) == std::future_status::timeout,
            "reader bypassed source chunk lock");
    guard.Open();
    holder.get(); blocked.get(); reader.get();
    const auto after = Access::Snapshot(map, 0);
    for (size_t chunk = 0; chunk < after.size(); ++chunk)
        Require(after[chunk].count == residents - remove &&
                (after[chunk].handle != before[chunk].handle) == fresh,
                "held-operation source count/handle differs");
}

void CheckDeltaFallback() {
    Map map(std::vector<Map::LevelConfig>{Config(12, 0), Config(12, kDestination)});
    map.NotifyBucketCreated(0); map.NotifyBucketCreated(kDestination);
    map.SetInsertDeltaCap(0);
    std::vector<uint64_t> main, delta;
    for (uint64_t i = 1; i <= 16; ++i) main.push_back((i << 53) | i);
    for (uint64_t i = 101; i <= 128; ++i) delta.push_back((i << 53) | i);
    map.PutHashBatch(main.data(), main.size(), 0);
    map.SetInsertDeltaCap(100000);
    map.PutHashBatch(delta.data(), delta.size(), 0);
    Require(map.InsertDeltaEntries() == delta.size(), "delta fallback fixture did not defer");
    std::vector<uint64_t> hashes = main;
    hashes.insert(hashes.end(), delta.begin(), delta.end());
    Bytes masks(hashes.size(), 1);
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data(), masks.data(), hashes.size(), 1, kDestination, {0});
        Require(stats.removed_routes == hashes.size() && stats.inserted_routes == hashes.size() &&
                stats.remove_locks.stream_chunks == 0 && stats.remove_locks.inplace_chunks == 0,
                "delta retirement incorrectly used exact packed-size path");
    }
    Require(map.InsertDeltaEntries() == 0 && map.GetLevelPackedEntryCount(0) == 0,
            "delta/main source retirement count differs");
    for (uint64_t hash : hashes) {
        const auto candidates = map.GetByHash(hash);
        Require(Contains(candidates, kDestination) && !Contains(candidates, 0),
                "delta fallback lost replacement or retained source");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const bool no_shrink = argc == 2 && std::string(argv[1]) == "--no-shrink";
        Require(argc == 1 || no_shrink, "unexpected test argument");
        if (no_shrink) {
            Require(std::getenv("AXIOM_NO_SHRINK") != nullptr, "no-shrink test lacks environment gate");
            CheckFixture(12, 8, true, true);
            CheckFixture(12, 8, true, false);
        } else {
            for (unsigned bpe : {1u, 2u, 3u, 4u, 7u, 8u, 9u, 12u, 15u, 16u, 17u,
                                 31u, 32u, 33u, 63u, 64u, 65u})
                CheckFixture(bpe, 8, false, true);
            // Both physical source levels, duplicate values and progressively
            // consumed masks must match the scalar byte/padding oracle across
            // every bounded-word byte width and the arbitrary-width fallback.
            for (size_t inputs : {9u, 15u, 16u, 17u, 25u, 33u, 41u, 49u,
                                   57u, 63u, 64u, 65u, 129u})
                CheckFixture(12, inputs, false, false);
            CheckFixture(17, 17, false, false);
            CheckIndependentChunks(false);
            CheckIndependentChunks(true);
            CheckDeltaFallback();
            Require(totals.same != 0 && totals.fresh != 0 && totals.empty != 0 &&
                    totals.avoided != 0, "fixture missed an optimization case");
        }
        std::cout << "packed retirement: chunks=" << totals.chunks
                  << " same-class=" << totals.same << " fresh=" << totals.fresh
                  << " empty=" << totals.empty << " avoided-request-bytes=" << totals.avoided
                  << "; exact scalar bytes/padding/provenance/candidates/capacities and "
                     "held independent chunks passed\n";
    } catch (const std::exception& error) {
        std::cerr << "packed retirement test failed: " << error.what() << '\n';
        return 1;
    }
}
