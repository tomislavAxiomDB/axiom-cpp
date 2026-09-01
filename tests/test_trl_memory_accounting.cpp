#include "trl_map.h"

#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

int main() {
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
