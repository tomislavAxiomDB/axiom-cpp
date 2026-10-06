#pragma once

#include "axiom/snapshot.h"
#include "axiom/slice.h"
#include <optional>

namespace axiom {

// Public engine options. Families share these budgets and compaction policy.
// Default geometry follows the validated configuration; WAL remains enabled
// by default. Atomic batches currently require disable_wal until replay lands.
struct Options {
    bool create_if_missing = true;
    bool error_if_exists = false;
    bool disable_wal = false;
    size_t memory_budget_bytes = 637534208;
    uint32_t memtable_shards = 32;
    bool adaptive_memtable_shards = true;
    // Zero derives shard size from the total memory budget.
    size_t memtable_bytes = 0;
    uint32_t flush_threads = 8;
    uint32_t compaction_threads = 4;
    uint32_t merge_partitions = 2;
    uint32_t k_l0 = 8;
    uint32_t k_general = 8;
    uint32_t l0_generations = 4;
    uint32_t routing_bits = 24;
    uint32_t routing_lookahead_bits = 8;
    bool align_small_records = true;
};

struct ReadOptions {
    // Empty means latest visibility. A copied option retains its snapshot.
    Snapshot snapshot;
    // Half-open iterator/scan bounds. A call borrows these bytes; a persistent
    // iterator copies them when it is created.
    std::optional<Slice> iterate_lower_bound = std::nullopt;
    std::optional<Slice> iterate_upper_bound = std::nullopt;
    // Treat the complete seek target as the prefix; an empty target matches all.
    bool prefix_same_as_start = false;
};

struct WriteOptions {
    // Return Busy before installing/logging this write when engine admission
    // would wait. This is not a wall-clock deadline for allocation or execution.
    bool no_slowdown = false;
    // Synchronous durability is deferred to the WAL recovery milestone.
    // Requesting it currently returns NotSupported before any write effect.
    bool sync = false;
};

} // namespace axiom
