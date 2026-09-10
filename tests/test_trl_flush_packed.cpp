#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr size_t kHeader = 13;
constexpr size_t kBitmap = 128;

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
    map.PutHashBatch(hashes.data(), hashes.size(), value, std::string(),
                     replaced != nullptr, append);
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
