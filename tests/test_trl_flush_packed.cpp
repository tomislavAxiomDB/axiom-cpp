#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace axiom {

// No production diagnostics or storage: inspect the actual register kernel
// separately from the packed-route mutation exercised below.
struct TRLMapDistinctHashTestAccess {
    static constexpr unsigned kPrecision = TRLMap::kDistinctHllPrecision;
    using Registers = std::array<uint8_t, TRLMap::kDistinctHllRegisters>;
    static void Batch(TRLMap& map, const uint64_t* hashes, size_t n) {
        map.ObserveDistinctHashes(hashes, n);
    }
    static void Scalar(TRLMap& map, uint64_t hash, unsigned known_bits = 64) {
        map.ObserveDistinctHashPrefix(hash, known_bits);
    }
    static uint64_t Count(const TRLMap& map) {
        return map.distinct_hll_observations_.load(std::memory_order_relaxed);
    }
    static Registers Snapshot(const TRLMap& map) {
        Registers registers{};
        for (size_t i = 0; i < registers.size(); ++i)
            registers[i] = map.distinct_hll_[i].load(std::memory_order_relaxed);
        return registers;
    }
};

}  // namespace axiom

namespace {

constexpr size_t kHeader = 13;
constexpr size_t kBitmap = 128;
using HllAccess = axiom::TRLMapDistinctHashTestAccess;

struct HllOracle {
    HllAccess::Registers registers{};
    uint64_t observations = 0;

    void Observe(uint64_t hash, unsigned known_bits = 64) {
        if (known_bits < HllAccess::kPrecision) return;
        // Independent bit-at-a-time censored-prefix rank, not the production
        // clz/shift implementation or the production register-only helper.
        const size_t index = hash >> (64 - HllAccess::kPrecision);
        uint8_t rank = 1;
        for (unsigned bit = HllAccess::kPrecision;
             bit < std::min(known_bits, 64u); ++bit) {
            if ((hash >> (63 - bit)) & 1u) break;
            ++rank;
        }
        registers[index] = std::max(registers[index], rank);
        ++observations;
    }

    void Check(const axiom::TRLMap& map) const {
        if (HllAccess::Count(map) != observations ||
            HllAccess::Snapshot(map) != registers)
            throw std::runtime_error("HLL register/count oracle mismatch");
    }
};

void CheckHllBatches() {
    axiom::TRLMap scalar(1024, 8, 16);
    axiom::TRLMap batched(1024, 8, 16);
    HllOracle oracle;
    uint64_t first = UINT64_C(0x9876543210abcdef);
    HllAccess::Batch(batched, nullptr, 0);
    HllAccess::Batch(batched, nullptr, 17);
    HllAccess::Batch(batched, &first, 0);
    oracle.Check(batched);
    if (batched.GetDistinctHashEstimate() != 0)
        throw std::runtime_error("empty HLL became visible");

    // Size one takes the exact first-observation path shared with a larger
    // batch, and must publish nonzero immediately after updating its register.
    HllAccess::Batch(batched, &first, 1);
    HllAccess::Scalar(scalar, first);
    oracle.Observe(first);
    oracle.Check(batched);
    if (batched.GetDistinctHashEstimate() != 1)
        throw std::runtime_error("first HLL observation not visible");

    std::mt19937_64 random(0xf13a57u);
    std::vector<uint64_t> hashes{0, UINT64_MAX, first, first};
    for (size_t i = 0; i < 32768; ++i) {
        hashes.push_back(random());
        if (i % 7 == 0) hashes.push_back(hashes.back());
    }
    size_t cursor = 0;
    for (size_t count : {size_t{1}, size_t{2}, size_t{17}, size_t{1024},
                         hashes.size() - 1044}) {
        HllAccess::Batch(batched, hashes.data() + cursor, count);
        for (size_t i = cursor; i < cursor + count; ++i) {
            HllAccess::Scalar(scalar, hashes[i]);
            oracle.Observe(hashes[i]);
        }
        cursor += count;
        oracle.Check(batched);
        oracle.Check(scalar);
        if (batched.GetDistinctHashEstimate() != scalar.GetDistinctHashEstimate())
            throw std::runtime_error("batched/scalar cardinality differs");
    }
    if (cursor != hashes.size()) throw std::runtime_error("incomplete HLL fixture");

    const uint64_t distinct = batched.GetDistinctHashEstimate();
    for (size_t repeat = 0; repeat < 3; ++repeat) {
        HllAccess::Batch(batched, hashes.data(), hashes.size());
        for (uint64_t hash : hashes) oracle.Observe(hash);
        oracle.Check(batched);
        if (batched.GetDistinctHashEstimate() != distinct)
            throw std::runtime_error("repeated batch changed distinct estimate");
    }

    // Recovery still uses the scalar censored-prefix observer. Too-short
    // prefixes do not count; exhausted prefixes and zero hashes retain their
    // original ranks. Mix them with full-hash batches rather than replacing
    // recovery's geometry or pretending padded suffixes are known bits.
    for (unsigned bits : {0u, 13u, 14u, 15u, 32u, 63u, 64u}) {
        for (uint64_t hash : {uint64_t{0}, UINT64_MAX, first}) {
            const uint64_t prefix = bits == 0 ? 0 : bits == 64 ? hash
                : hash & (UINT64_MAX << (64 - bits));
            HllAccess::Scalar(batched, prefix, bits);
            oracle.Observe(prefix, bits);
            oracle.Check(batched);
        }
    }
    HllAccess::Batch(batched, hashes.data(), hashes.size());
    for (uint64_t hash : hashes) oracle.Observe(hash);
    oracle.Check(batched);
}

void CheckConcurrentHllBatches() {
    constexpr size_t kThreads = 4;
    constexpr size_t kRepeats = 8;
    axiom::TRLMap map(1024, 8, 16);
    HllOracle oracle;
    std::array<std::vector<uint64_t>, kThreads> inputs;
    for (size_t worker = 0; worker < kThreads; ++worker) {
        std::mt19937_64 random(0xb4a7u + worker);
        for (size_t i = 0; i < 8192; ++i)
            inputs[worker].push_back(i % 3 == 0 ? UINT64_C(0x0123456789abcdef)
                                               : random());
        oracle.Observe(inputs[worker][0]);
        for (size_t repeat = 0; repeat < kRepeats; ++repeat)
            for (uint64_t hash : inputs[worker]) oracle.Observe(hash);
    }
    std::mutex mutex;
    std::condition_variable cv;
    size_t ready = 0;
    bool go = false;
    std::atomic<size_t> completed{0};
    std::array<std::thread, kThreads> workers;
    for (size_t worker = 0; worker < kThreads; ++worker) {
        workers[worker] = std::thread([&, worker] {
            HllAccess::Batch(map, inputs[worker].data(), 1);
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++ready;
                cv.notify_all();
                cv.wait(lock, [&] { return go; });
            }
            for (size_t repeat = 0; repeat < kRepeats; ++repeat)
                HllAccess::Batch(map, inputs[worker].data(), inputs[worker].size());
            completed.fetch_add(1, std::memory_order_release);
        });
    }
    bool invalid = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return ready == kThreads; });
        invalid = HllAccess::Count(map) != kThreads ||
                  map.GetDistinctHashEstimate() == 0;
        go = true;
    }
    cv.notify_all();
    uint64_t previous_count = kThreads;
    do {
        const uint64_t count = HllAccess::Count(map);
        invalid |= count < previous_count || count > oracle.observations ||
                   map.GetDistinctHashEstimate() == 0;
        previous_count = count;
        std::this_thread::yield();
    } while (completed.load(std::memory_order_acquire) != kThreads);
    for (auto& worker : workers) worker.join();
    if (invalid) throw std::runtime_error("concurrent HLL publication/count failure");
    oracle.Check(map);
    const uint64_t distinct = map.GetDistinctHashEstimate();
    HllAccess::Batch(map, inputs[0].data(), inputs[0].size());
    for (uint64_t hash : inputs[0]) oracle.Observe(hash);
    oracle.Check(map);
    if (map.GetDistinctHashEstimate() != distinct)
        throw std::runtime_error("concurrent repeated observations changed estimate");
}

// Independent, bit-at-a-time checkpoint codec. Neither expected bytes nor
// resident decoding uses the production packed access/copy helpers.
uint64_t ReadBits(const uint8_t* bytes, size_t offset, unsigned width) {
    uint64_t value = 0;
    for (unsigned bit = 0; bit < width; ++bit)
        value |= uint64_t{(bytes[(offset + bit) / 8] >>
                          ((offset + bit) % 8)) & 1u} << bit;
    return value;
}

void WriteBits(uint8_t* bytes, size_t offset, uint64_t value, unsigned width) {
    for (unsigned bit = 0; bit < width; ++bit) {
        const uint8_t mask = static_cast<uint8_t>(1u << ((offset + bit) % 8));
        uint8_t& byte = bytes[(offset + bit) / 8];
        byte = static_cast<uint8_t>((byte & ~mask) |
                                   (((value >> bit) & 1u) ? mask : 0));
    }
}

struct Entry {
    uint64_t lookahead;
    uint64_t value;
};
using Runs = std::map<uint64_t, std::vector<Entry>>;

std::vector<uint8_t> Capture(axiom::TRLMap& map, uint64_t chunk) {
    std::vector<uint8_t> bytes(map.GetSerializedChunkSize(chunk));
    if (!bytes.empty() && map.SerializeChunk(chunk, bytes.data(), bytes.size()) != bytes.size())
        throw std::runtime_error("could not serialize test chunk");
    return bytes;
}

Runs Decode(axiom::TRLMap& map, const axiom::TRLMap::LevelLayout& layout) {
    Runs runs;
    for (uint64_t local = 0; local < layout.chunkCount; ++local) {
        const auto bytes = Capture(map, layout.baseChunk + local);
        if (bytes.empty()) continue;
        if (bytes.size() < kHeader + kBitmap)
            throw std::runtime_error("short checkpoint");
        const uint64_t count = ReadBits(bytes.data(), 72, 32);
        size_t entry = 0;
        for (uint64_t slot = 0; slot < 1024; ++slot) {
            if (!ReadBits(bytes.data() + kHeader, slot, 1)) continue;
            auto& run = runs[local * 1024 + slot];
            for (;;) {
                if (entry >= count) throw std::runtime_error("resident run underrun");
                const size_t bit = entry++ * layout.bitsPerEntry;
                const uint8_t* packed = bytes.data() + kHeader + kBitmap;
                run.push_back({ReadBits(packed, bit + 1, layout.cfg.lookaheadBits),
                               ReadBits(packed, bit + 1 + layout.cfg.lookaheadBits,
                                        layout.cfg.valueBits)});
                if (ReadBits(packed, bit, 1)) break;
            }
        }
        if (entry != count) throw std::runtime_error("unowned resident entries");
    }
    return runs;
}

void CheckBytes(axiom::TRLMap& map, const Runs& runs, const char* phase) {
    const auto layout = map.GetLevelLayout().at(0);
    for (uint64_t local = 0; local < layout.chunkCount; ++local) {
        const auto first = runs.lower_bound(local * 1024);
        const auto last = runs.lower_bound((local + 1) * 1024);
        size_t count = 0;
        for (auto it = first; it != last; ++it) count += it->second.size();
        const uint64_t chunk = layout.baseChunk + local;
        const auto actual = Capture(map, chunk);
        if (actual.empty() && count == 0) continue;  // untouched lazy segment
        const size_t payload = (((count + 3) & ~size_t{3}) * layout.bitsPerEntry + 7) / 8;
        std::vector<uint8_t> expected(kHeader + kBitmap + payload, 0);
        WriteBits(expected.data(), 0, chunk, 64);
        WriteBits(expected.data(), 64, layout.bitsPerEntry, 8);
        WriteBits(expected.data(), 72, count, 32);
        size_t entry = 0;
        for (auto it = first; it != last; ++it) {
            WriteBits(expected.data() + kHeader, it->first % 1024, 1, 1);
            for (size_t i = 0; i < it->second.size(); ++i) {
                uint8_t* packed = expected.data() + kHeader + kBitmap;
                const size_t bit = entry++ * layout.bitsPerEntry;
                WriteBits(packed, bit, i + 1 == it->second.size(), 1);
                WriteBits(packed, bit + 1, it->second[i].lookahead, layout.cfg.lookaheadBits);
                WriteBits(packed, bit + 1 + layout.cfg.lookaheadBits,
                          it->second[i].value, layout.cfg.valueBits);
            }
        }
        // Include all rounded-four-entry padding read by the lookup kernel.
        if (actual != expected) {
            std::cerr << "flush byte oracle mismatch phase=" << phase
                      << " bpe=" << layout.bitsPerEntry << " chunk=" << chunk << '\n';
            throw std::runtime_error("packed bytes differ");
        }
    }
}

std::vector<uint64_t> Batch(const std::vector<uint64_t>& slots, size_t per_slot,
                            uint64_t seed) {
    std::mt19937_64 random(seed);
    std::vector<uint64_t> hashes;
    for (uint64_t slot : slots) {
        for (size_t i = 0; i < per_slot; ++i) {
            const uint64_t hash = (slot << 53) | (random() & ((UINT64_C(1) << 53) - 1));
            hashes.push_back(hash);
            if (i % 7 == 0) hashes.push_back(hash);
        }
    }
    std::shuffle(hashes.begin(), hashes.end(), random);
    return hashes;
}

void Apply(axiom::TRLMap& map, std::vector<uint64_t> hashes, uint16_t value,
           const char* phase, bool append = false, std::set<uint64_t>* replaced = nullptr) {
    const auto layout = map.GetLevelLayout().at(0);
    Runs expected = Decode(map, layout);
    std::vector<uint64_t> sorted = hashes;
    std::stable_sort(sorted.begin(), sorted.end());
    if (replaced != nullptr) {
        for (uint64_t hash : sorted) {
            const uint64_t chunk = (hash >> (64 - layout.cfg.bitSpacePower)) / 1024;
            if (replaced->insert(chunk).second)
                expected.erase(expected.lower_bound(chunk * 1024),
                               expected.lower_bound((chunk + 1) * 1024));
        }
    }
    const unsigned width = std::min<unsigned>(map.GetValueWidth(value), layout.cfg.lookaheadBits);
    for (uint64_t hash : sorted) {
        const uint64_t slot = hash >> (64 - layout.cfg.bitSpacePower);
        uint64_t lookahead = 0;
        for (unsigned bit = 0; bit < width; ++bit)
            lookahead = (lookahead << 1) |
                        ((hash >> (63 - layout.cfg.bitSpacePower - bit)) & 1u);
        const Entry entry{lookahead, static_cast<uint64_t>(value - layout.cfg.valueMin)};
        if (append) expected[slot].push_back(entry);
        else expected[slot].insert(expected[slot].begin(), entry);
    }
    const uint64_t observations_before = HllAccess::Count(map);
    map.PutHashBatch(hashes.data(), hashes.size(), value, std::string(),
                     replaced != nullptr, append);
    if (HllAccess::Count(map) != observations_before + hashes.size())
        throw std::runtime_error("public PutHashBatch observation count differs");
    CheckBytes(map, expected, phase);
    for (uint64_t hash : sorted) {
        const auto candidates = map.GetByHash(hash);
        if (std::find(candidates.begin(), candidates.end(), value) == candidates.end())
            throw std::runtime_error(std::string("new route unreadable: ") + phase);
    }
}

void CheckGeometry(unsigned bpe) {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = 11;  // two chunks; BPE is independent of hash-space size
    cfg.lookaheadBits = bpe >= 63 ? 52 : bpe - 3;
    cfg.valueBits = bpe - 1 - cfg.lookaheadBits;
    cfg.valueMin = 37;
    cfg.valueMax = 40;
    // Even BPE65 is legal: only11+52 hash bits are extracted; its12-bit
    // value field deliberately crosses the64-bit packed-entry boundary.
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(38, cfg.bitSpacePower + cfg.lookaheadBits / 2);
    const std::vector<uint64_t> resident_slots{
        0, 1, 3, 17, 62, 63, 64, 65, 127, 128, 511, 512, 700, 1022, 1023,
        1024, 1025, 1087, 1088, 1535, 1536, 2046, 2047};
    Apply(map, Batch(resident_slots, 3, bpe + 1), 37, "empty prepend");
    Apply(map, Batch({0, 3, 63, 64, 127, 512, 1023, 1024, 1536, 2047}, 9, bpe + 2),
          38, "mixed-width residents");
    Apply(map, Batch({2, 66, 129, 513, 1026, 1537}, 7, bpe + 3),
          39, "empty slots between resident spans");
    Apply(map, Batch({1, 63, 128, 700, 1023, 1024, 1088, 2046}, 11, bpe + 4),
          40, "occupied slots and untouched suffix");
    Apply(map, Batch({64}, 257, bpe + 5), 37, "long duplicate run and pending suffix");

    if (!map.BeginValueWidthRefresh(38)) throw std::runtime_error("cannot start append epoch");
    Apply(map, Batch({0, 2, 63, 64, 67, 1023, 1024, 1089, 2047}, 13, bpe + 6),
          38, "append old-prefix/full-suffix", true);
    Apply(map, Batch({64, 127, 1024, 2047}, 2, bpe + 7),
          38, "append later batch", true);

    std::set<uint64_t> replaced;
    map.BeginReplaceEpoch();
    Apply(map, Batch({0, 66, 1023}, 3, bpe + 8), 39,
          "replace first chunk first touch", false, &replaced);
    Apply(map, Batch({1, 66, 1024, 2047}, 5, bpe + 9), 39,
          "replace repeated first and new second chunk", false, &replaced);
    Apply(map, Batch({1025, 2046}, 1, bpe + 10), 39,
          "replace repeated second chunk", false, &replaced);
    replaced.clear();
    map.BeginReplaceEpoch();
    Apply(map, Batch({63, 1024}, 2, bpe + 11), 40,
          "new replace epoch", false, &replaced);
}

}  // namespace

int main() {
    try {
        CheckHllBatches();
        CheckConcurrentHllBatches();
        for (unsigned bpe : {4u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u, 33u,
                             63u, 64u, 65u})
            CheckGeometry(bpe);
    } catch (const std::exception& error) {
        std::cerr << "test_trl_flush_packed failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "TRL flush packed byte oracle passed\n";
    return 0;
}
