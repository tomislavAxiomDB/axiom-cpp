#include "trl_map.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
bool CheckSparseLevels() {
    // A partial segment, an entirely unmaterialized middle level, and two
    // nonadjacent populated segments exercise both skip and rounding paths.
    std::vector<axiom::TRLMap::LevelConfig> config(3);
    const unsigned powers[] = {14, 24, 25};
    for (size_t i = 0; i < config.size(); ++i) {
        config[i].bitSpacePower = powers[i];
        config[i].lookaheadBits = 32 - powers[i];
        config[i].valueBits = 1;
        config[i].valueMin = static_cast<uint16_t>(2 * i);
        config[i].valueMax = static_cast<uint16_t>(2 * i + 1);
    }
    axiom::TRLMap map(config);
    std::vector<std::vector<uint64_t>> hashes(3);
    std::mt19937_64 rng(17);
    for (size_t i = 0; i < 4096; ++i) hashes[0].push_back(rng());
    for (uint64_t i = 0; i < 64; ++i) {
        hashes[2].push_back(i << 40);
        hashes[2].push_back(UINT64_MAX - (i << 40));
    }
    for (size_t i = 0; i < config.size(); ++i) {
        if (!hashes[i].empty())
            map.PutHashBatch(hashes[i].data(), hashes[i].size(),
                             config[i].valueMin, std::string());
    }
    map.AdjustRetiringLevel(2, 1);
    const auto memory = map.GetMemoryBreakdown();
    uint64_t total_used = 0, total_table = 0, total_empty = 0;
    uint64_t total_capacity = 0, total_segments = 0;
    for (size_t i = 0; i < config.size(); ++i) {
        std::map<uint64_t, uint64_t> chunk_counts;
        std::map<uint64_t, bool> segments;
        for (uint64_t hash : hashes[i]) {
            const uint64_t chunk = hash >> (64 - powers[i] +
                                            axiom::kTrlSlotsPerChunkLog2);
            ++chunk_counts[chunk];
            segments[chunk / 4096] = true;
        }
        uint64_t used = 0, attached = 0;
        for (const auto& entry : chunk_counts)
            used += (entry.second * (34 - powers[i]) + 7) / 8;
        const uint64_t nominal = UINT64_C(1) <<
            (powers[i] - axiom::kTrlSlotsPerChunkLog2);
        for (const auto& segment : segments)
            attached += std::min<uint64_t>(4096, nominal - segment.first * 4096);
        const uint64_t table = attached * sizeof(axiom::Chunk);
        const uint64_t empty = (attached - chunk_counts.size()) * sizeof(axiom::Chunk);
        const auto& level = memory.levels.at(i);
        if (level.nominal_chunks != nominal || level.entries != hashes[i].size() ||
            level.attached_chunks != attached || level.used_entry_bytes != used ||
            level.table_bytes != table || level.empty_table_bytes != empty ||
            level.cap_entry_bytes != map.GetLevelEntriesCapacityBytes(i) ||
            level.retiring != (i == 2)) {
            std::cerr << "sparse segment accounting mismatch level=" << i << '\n';
            return false;
        }
        total_used += used;
        total_table += table;
        total_empty += empty;
        total_capacity += level.cap_entry_bytes;
        total_segments += segments.size();
    }
    const auto& retiring = memory.levels[2];
    if (memory.entries != 4224 || memory.live_entries != memory.entries ||
        memory.buffer_used_bytes != total_used ||
        memory.buffer_cap_bytes != total_capacity ||
        memory.buffer_cap_bytes != map.GetTotalEntriesCapacityBytes() ||
        memory.table_bytes != total_table || memory.main_table_bytes != total_table ||
        memory.empty_table_bytes != total_empty ||
        memory.attached_segs != total_segments || memory.useful_segs != total_segments ||
        memory.table_bytes + memory.seg_slack_bytes != total_segments * memory.seg_bytes ||
        memory.retiring_entries != retiring.entries ||
        memory.retiring_buffer_cap_bytes != retiring.cap_entry_bytes ||
        memory.retiring_buffer_used_bytes != retiring.used_entry_bytes ||
        memory.retiring_table_bytes != retiring.table_bytes ||
        memory.retiring_empty_table_bytes != retiring.empty_table_bytes) {
        std::cerr << "sparse segment aggregate or retirement accounting mismatch\n";
        return false;
    }
    map.AdjustRetiringLevel(2, -1);
    return true;
}
}  // namespace

int main() {
    setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    if (!CheckSparseLevels()) return 1;
    axiom::TRLMap::LevelConfig level;
    level.bitSpacePower = 14;
    level.lookaheadBits = 8;
    level.valueBits = 1;
    level.valueMin = 0;
    level.valueMax = 1;

    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{level});
    std::vector<uint64_t> hashes(4096);
    std::mt19937_64 rng(0x4d454d4f52594c45ULL);
    for (uint64_t& hash : hashes) hash = rng();
    map.PutHashBatch(hashes.data(), hashes.size(), 0, std::string());

    const auto memory = map.GetMemoryBreakdown();
    if (memory.entries != hashes.size() || memory.attached_segs == 0 ||
        memory.seg_bytes == 0) {
        std::cerr << "fixture did not materialize route chunks\n";
        return 1;
    }

    const uint64_t requested_segments =
        memory.attached_segs * memory.seg_bytes;
    if (memory.chunk_segment_requested_bytes != requested_segments ||
        memory.table_bytes + memory.seg_slack_bytes != requested_segments) {
        std::cerr << "chunk fields do not cover the complete segment allocation\n";
        return 1;
    }
    if (memory.chunk_segment_allocation_bytes < requested_segments ||
        memory.chunk_segment_allocator_overhead_bytes !=
            memory.chunk_segment_allocation_bytes - requested_segments) {
        std::cerr << "chunk allocator overhead is missing or inconsistent\n";
        return 1;
    }
    if (memory.chunk_directory_requested_bytes == 0 ||
        memory.chunk_directory_allocation_bytes <
            memory.chunk_directory_requested_bytes ||
        memory.chunk_directory_allocator_overhead_bytes !=
            memory.chunk_directory_allocation_bytes -
                memory.chunk_directory_requested_bytes) {
        std::cerr << "chunk directory allocation is missing or inconsistent\n";
        return 1;
    }
    if (memory.lock_bytes == 0 ||
        memory.lock_allocation_bytes < memory.lock_bytes ||
        memory.lock_allocator_overhead_bytes !=
            memory.lock_allocation_bytes - memory.lock_bytes) {
        std::cerr << "chunk lock allocation is missing or inconsistent\n";
        return 1;
    }

    const uint64_t topology =
        memory.chunk_segment_allocation_bytes +
        memory.chunk_directory_allocation_bytes +
        memory.lock_allocation_bytes +
        memory.migration_authority_allocation_bytes +
        memory.migration_retirement_allocation_bytes;
    const uint64_t topology_malloc =
        memory.chunk_directory_allocation_bytes +
        memory.lock_allocation_bytes +
        memory.migration_authority_allocation_bytes +
        memory.migration_retirement_allocation_bytes;
    if (memory.topology_allocation_bytes != topology ||
        memory.topology_malloc_allocation_bytes != topology_malloc ||
        memory.migration_authority_requested_bytes != 0 ||
        memory.migration_authority_allocation_bytes != 0 ||
        memory.migration_retirement_requested_bytes != 0 ||
        memory.migration_retirement_allocation_bytes != 0) {
        std::cerr << "TRLMap topology total is incomplete\n";
        return 1;
    }

    std::cout << "TRLMap memory accounting passed: requested_segments="
              << requested_segments
              << " allocated_segments="
              << memory.chunk_segment_allocation_bytes
              << " topology=" << memory.topology_allocation_bytes << '\n';
    return 0;
}
