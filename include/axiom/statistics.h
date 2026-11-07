#pragma once

#include "axiom/status.h"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace axiom {
class DB;

// Cold diagnostics, sampled independently while the database continues to run.
// Counters restart when the database is reopened. Collection adds no per-key
// state or hot-path instrumentation. Routing accounting walks the existing
// routing structures; collect periodically, never on each request.
struct StatisticsSnapshot {
    uint64_t snapshots = 0;
    uint64_t transactions = 0;
    uint64_t transaction_locks = 0;
    uint64_t transaction_lock_waiters = 0;
    uint64_t compaction_filter_refusals = 0;
    uint64_t write_pressure_percent = 0;
    uint64_t immutable_memtable_sets = 0;
    uint64_t retired_empty_memtable_sets = 0;
    uint64_t no_slowdown_rejections = 0;
    uint64_t logger_errors = 0; // Diagnostic failures, independent of mutation success.
    // Existing per-DB sticky errors and retry/close state. Zero errors do not
    // certify data integrity. Retrying I/O remains governed by native policy.
    uint64_t wal_error = 0;
    uint64_t terminal_io_error = 0;
    uint64_t io_retrying_requests = 0;
    uint64_t shutdown_in_progress = 0;
    uint64_t requires_reopen = 0;
    uint64_t background_error = 0;
    uint64_t failed_background_jobs = 0;
    uint64_t background_recovery_requires_reopen = 0;
    uint64_t read_only_error = 0;

    // Allocated routing capacity, excluding fences. This is not process RSS.
    uint64_t routing_bytes_without_fences = 0;
    uint64_t physical_route_entries = 0;
    uint64_t duplicate_route_entries = 0;
    uint64_t migration_flips_during_walk = 0;
    // Absent for an empty table or a walk that crossed a migration flip.
    std::optional<double> routing_bits_per_entry_without_fences;

    // Disk lookup paths, including misses, rather than all DB::Get calls.
    uint64_t disk_gets = 0;
    uint64_t probes = 0;
    uint64_t false_probes = 0;
    uint64_t stale_probes = 0;
    uint64_t page_reads = 0; // Includes cached scan prefixes, not just physical I/O.
    uint64_t get_device_ops = 0;
    uint64_t get_device_ns = 0;
    uint64_t scan_device_ops = 0;
    uint64_t scan_device_ns = 0;
    uint64_t scan_calls = 0;
    uint64_t scan_waves = 0;
    uint64_t scan_runs_consulted = 0;
    uint64_t scan_memtable_tail_records = 0;
    uint64_t scan_memtable_index_builds = 0;
    uint64_t scan_pages_read = 0;
    uint64_t scan_pages_decoded = 0;
    uint64_t obsolete_file_bytes = 0;
    uint64_t reclamation_errors = 0;
    std::vector<uint64_t> runs_per_tier;

    // These belong to the backing storage pool, which may be shared. Collected
    // only when the DB property reports an engine-owned pool. The current
    // public Options facade does not report an externally supplied Mount;
    // its owner can supply that Mount's counters here before formatting.
    // Absence is not zero allocation. These are not heap allocation or RSS.
    struct StoragePool {
        uint64_t allocated_bytes = 0;
        uint64_t peak_allocated_bytes = 0;
        uint64_t peak_occupied_bytes = 0;
        uint64_t retired_pinned_bytes = 0;
    };
    std::optional<StoragePool> storage_pool;

    // Per-database sync counters only; process-global WAL pipeline counters
    // are deliberately excluded. Absent when WAL is disabled.
    struct Wal {
        uint64_t sync_requests = 0;
        uint64_t sync_completions = 0;
        uint64_t sync_errors = 0;
        bool sync_busy = false;
    };
    std::optional<Wal> wal;
};

// The caller keeps db alive. A close during collection can return
// ShutdownInProgress. On failure, output is unchanged; no partial sample is
// returned. This does not establish database readiness or a consistent read
// snapshot across metrics.
Status CollectStatistics(const DB& db, StatisticsSnapshot* output);

// Prometheus text exposition 0.0.4, with fixed names and types. Optional
// instance values must be UTF-8 without NUL and are escaped as label values.
// Device-service time is summed I/O service after admission (excluding cache hits), in seconds,
// not request latency. Integer counters retain their exact decimal values in
// the text. On failure, output is unchanged. Formatting performs no DB work.
// HTTP callers should use Content-Type: text/plain; version=0.0.4; charset=utf-8.
// Format contract: https://prometheus.io/docs/instrumenting/exposition_formats/
Status FormatPrometheus(const StatisticsSnapshot& snapshot, std::string* output,
                        std::string_view instance = {});

} // namespace axiom
