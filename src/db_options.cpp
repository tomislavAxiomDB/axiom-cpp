#include "db_options.h"

namespace axiom {
Status BuildPublicDatabaseConfig(const Options& options, const std::string& directory,
                                 DatabaseConfig* output) {
        DatabaseConfig config;
        if (!output || options.memtable_shards == 0) return Status::InvalidArgument("invalid options mapping output or shard count");
        config.data_directory = directory;
        config.logger = options.logger;
        config.abort_on_invariant_violation = options.abort_on_invariant_violation;
        config.column_family_key_space = true;
        config.create_if_missing = options.create_if_missing;
        config.error_if_exists = options.error_if_exists;
        config.disable_wal = options.disable_wal;
        config.size_tiered = true; config.rolling_bottom = true;
        config.optional_compaction_mode = OptionalCompactionMode::kPaced;
        config.memtable_pipeline_budget_bytes = options.memory_budget_bytes;
        config.resident_pipeline_budget_bytes = 0;
        config.num_memtables = options.memtable_shards;
        config.max_memtable_size = options.memtable_bytes ? options.memtable_bytes : static_cast<size_t>(
            static_cast<__uint128_t>(options.memory_budget_bytes) * (11960320u * uint64_t{32}) /
            637534208 / options.memtable_shards);
        if (config.max_memtable_size < 4096 || config.max_memtable_size > options.memory_budget_bytes)
            return Status::InvalidArgument("invalid memtable size for memory budget");
        config.adaptive_memtable_shards = options.adaptive_memtable_shards;
        config.memtable_expected_entry_bytes = 128;
        config.max_immutable_memtable_sets = 4;
        config.flush_backlog_slowdown_sets = 2; config.flush_backlog_stop_sets = 4;
        config.delayed_write_bytes_per_sec = 33554432;
        config.l0_max_generations = options.l0_generations; config.l0_full_speed_generations = 2;
        config.k_l0 = options.k_l0; config.k_general = options.k_general;
        config.num_flush_threads = options.flush_threads;
        config.num_flush_sort_threads = 0;
        config.num_compaction_threads = options.compaction_threads;
        config.merge_partitions = options.merge_partitions;
        config.align_small_records = options.align_small_records;
        config.page_cache_bytes = 65536; config.page_cache_share_pipeline = true;
        config.fold_idle_ms = 3000; config.fold_min_runs = 2; config.fold_l0_min_runs = 1;
        config.trlmap_bit_space_power = options.routing_bits;
        config.trlmap_lookahead_bits = options.routing_lookahead_bits;
        config.trlmap_governor_fill_target = options.routing_fill_target;
        config.trlmap_governor_fpr = 0.05; config.trlmap_widen_poll_ms = 100;
        config.malloc_trim_interval_ms = 1000;
        *output = std::move(config);
        return {};
}
}
