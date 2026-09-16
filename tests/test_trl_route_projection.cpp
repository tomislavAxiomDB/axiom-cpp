#include "trl_map.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
bool Check(bool wide_level, bool narrowed, size_t records, bool timed) {
    constexpr uint16_t destination = 80;
    // Permuted contributors cross two physical levels. Repeated logical
    // values represent separate physical fragments, not duplicate mask bits.
    const std::vector<uint16_t> inputs{17, 10, 33, 30, 17, 12, 37, 33};
    std::vector<axiom::TRLMap::LevelConfig> configs(3);
    for (size_t li = 0; li < configs.size(); ++li) {
        auto& cfg = configs[li];
        cfg.bitSpacePower = 18;
        cfg.lookaheadBits = 8;
        cfg.valueBits = wide_level ? 4 : 3;
        cfg.valueMin = li == 0 ? 10 : li == 1 ? 30 : destination;
        cfg.valueMax = cfg.valueMin + (wide_level ? 15 : 7);
    }
    axiom::TRLMap map(configs);
    map.SetInsertDeltaCap(0);
    std::map<uint16_t, std::vector<uint64_t>> source;
    std::map<uint16_t, uint64_t> remaining;
    std::vector<uint64_t> hashes(records);
    std::vector<uint8_t> masks(records);
    uint64_t seed = UINT64_C(0xeafdf89758cb4123);
    for (size_t i = 0; i < records; ++i) {
        if (i % 4 == 0) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
        }
        // Four full hashes share the complete stored predicate. Removal
        // must preserve the multiset across independently handled frontiers.
        hashes[i] = (seed & UINT64_C(0xffffffff00000000)) | i;
        masks[i] = static_cast<uint8_t>(i % 255 + 1);
        for (size_t vi = 0; vi < inputs.size(); ++vi) {
            if ((masks[i] & (1u << vi)) == 0) continue;
            source[inputs[vi]].push_back(hashes[i]);
            ++remaining[inputs[vi]];
        }
    }
    // This logical value is in a touched level but absent from input_values.
    // Even an alias may not be consumed on another value's behalf.
    source[16].push_back(hashes.front());
    remaining[16] = 1;
    for (auto& [value, entries] : source) {
        if (narrowed) map.NotifyBucketCreatedCapped(value, 18 + value % 9);
        map.PutHashBatch(entries.data(), entries.size(), value, std::string());
    }
    uint64_t removed = 0, remove_ns = 0, insert_ns = 0, sort_ns = 0;
    const auto begin = std::chrono::steady_clock::now();
    constexpr size_t batch = 4093;  // deliberately splits alias groups
    for (size_t first = 0; first < records; first += batch) {
        const size_t count = std::min(batch, records - first);
        uint64_t expected = 0;
        for (size_t i = first; i < first + count; ++i) {
            for (size_t vi = 0; vi < inputs.size(); ++vi) {
                if ((masks[i] & (1u << vi)) == 0) continue;
                --remaining[inputs[vi]];
                ++expected;
            }
        }
        auto freeze = map.AcquireSweepWidthFreeze();
        const auto stats = map.RelocatePublishedHashBatchWidthFrozen(
            hashes.data() + first, masks.data() + first, count, 1,
            destination, inputs, -1, true);
        if (stats.source_routes != expected || stats.removed_routes != expected ||
            stats.inserted_routes != count || stats.reused_routes != 0)
            return false;
        removed += stats.removed_routes;
        remove_ns += stats.remove_ns;
        insert_ns += stats.insert_ns;
        sort_ns += stats.sort_ns;
        for (size_t i = first; i < first + count; ++i)
            if (masks[i] != 0) return false;
        for (const auto& [value, expected_count] : remaining)
            if (map.CountPackedEntriesForValuesWidthFrozen({value}) != expected_count)
                return false;
        if (map.CountPackedEntriesForValuesWidthFrozen({destination}) != first + count)
            return false;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - begin).count();
    for (uint64_t hash : hashes) {
        const auto found = map.GetByHash(hash);
        if (std::find(found.begin(), found.end(), destination) == found.end())
            return false;
    }
    const auto survivor = map.GetByHash(source[16].front());
    if (std::find(survivor.begin(), survivor.end(), 16) == survivor.end())
        return false;
    if (timed)
        std::cout << "route projection wide=" << wide_level << " narrowed=" << narrowed
                  << " records=" << records << " removed=" << removed
                  << " elapsed_ns=" << elapsed << " remove_ns=" << remove_ns
                  << " insert_ns=" << insert_ns << " sort_ns=" << sort_ns << '\n';
    return true;
}
}

int main(int argc, char** argv) {
    const bool timed = argc == 2 && std::string(argv[1]) == "--benchmark";
    for (bool wide : {false, true})
        for (bool narrowed : {false, true})
            if (!Check(wide, narrowed, timed ? 200000 : 8193, timed)) {
                std::cerr << "route projection mismatch wide=" << wide
                          << " narrowed=" << narrowed << '\n';
                return 1;
            }
    std::cout << "Route projection multiset and visibility tests passed\n";
}
