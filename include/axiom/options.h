#pragma once

#include "axiom/snapshot.h"
#include "axiom/slice.h"
#include "axiom/merge_operator.h"
#include "axiom/compaction_filter.h"
#include "axiom/clock.h"
#include "axiom/status.h"
#include <map>
#include <memory>
#include <optional>

namespace axiom {
class Logger;

// Public engine options. Families share these budgets and compaction policy.
// Default geometry follows the validated configuration; WAL remains enabled
// by default. Synchronous writes acknowledge after their complete WAL image is durable.
struct Options {
    // Runtime-only diagnostic sink. Null creates a per-database stderr sink
    // at INFO. Never serialized into OPTIONS or used to change engine geometry.
    std::shared_ptr<Logger> logger;
    // Runtime-only policy for internal invariant boundaries with safe unwind.
    // False reports Corruption and requires reopen; true emits the diagnostic
    // and aborts. Never changes checked input/I/O errors or persisted options.
    bool abort_on_invariant_violation = false;
    // Registered by column-family name (including "default"). Reopen requires
    // the same stable operator Name for every family with a persisted binding.
    std::map<std::string, std::shared_ptr<const MergeOperator>> merge_operators;
    std::map<std::string, std::shared_ptr<const CompactionFilter>> compaction_filters;
    // Optional TTL for a newly created default family, or assertions of
    // persisted family TTLs on reopen. Existing TTLs are loaded when omitted.
    // Enabling/disabling/changing TTL on an existing family is rejected.
    std::map<std::string, uint64_t> ttl_seconds;
    std::shared_ptr<const Clock> clock; // null uses the system UTC clock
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
    // Zero preserves the existing engine-derived fill target. Explicit targets
    // allow callers to reproduce their recorded configuration without env edits.
    double routing_fill_target = 0;
    bool align_small_records = true;
};

// Load the recorded public options, preserving runtime callbacks/Clock already
// present in *options, including its Logger and invariant-abort policy.
// Required merge/filter implementations must still be
// supplied by name. Does not open, repair, or change the database.
Status LoadOptions(const std::string& directory, Options* options);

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
    // Wait for the transaction's complete WAL image to reach durable storage.
    // Concurrent commits share barriers. Requires WAL enabled; an I/O error
    // leaves the commit outcome uncertain and must never be treated as rollback.
    bool sync = false;
    // Waiting for a pessimistic transaction's point/range locks. Ordinary
    // writes do not enter the lock manager when no such transactions exist.
    int64_t lock_timeout_ms = 1000;
};

// DB::ExportRange. An empty snapshot exports the range as of the call. The
// bundle names the family it will be ingested into; unset keeps the source
// family's id, which matches when both databases created it in the same order.
struct ExportRangeOptions {
    Snapshot snapshot;
    std::optional<uint32_t> destination_family_id;
};

struct IngestOptions {
    // Applies only to point/range lock conflicts. Validation still performs I/O.
    int64_t lock_timeout_ms = 1000;
    bool no_wait = false;
};

} // namespace axiom
