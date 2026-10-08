#pragma once
#include "read_workload_common.h"
#include "axiom/iterator.h"
#include "axiom/options.h"

#ifdef AXIOM_WORKLOAD_ROCKSDB
#include <rocksdb/db.h>
#include <rocksdb/cache.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/table.h>
#include <rocksdb/version.h>
#include <rocksdb/write_buffer_manager.h>
#include <dlfcn.h>
#else
#include "database.h"
#include "trl_map.h"
#endif

namespace {
#ifdef AXIOM_WORKLOAD_ROCKSDB
// Only the operations used by the shared model live in this adapter. It owns
// no per-key state. Returned values have the same owned-byte contract as Axiom.
class SnapshotEngine {
public:
    struct ReadOptions { std::shared_ptr<const rocksdb::Snapshot> snapshot; };
    struct Settings {
        rocksdb::Options options;
        rocksdb::BlockBasedTableOptions table;
        uint64_t pipeline_budget = 0;
        uint64_t cache_bytes = 0;
        bool production = false;
    };
    static void RequireExisting(Settings& settings) { settings.options.create_if_missing = false; }
    static Settings BuildSettings(const std::string&, size_t writers, uint64_t budget, bool production) {
        Settings result;
        result.production = production;
        auto& options = result.options;
        auto& table = result.table;
        options.create_if_missing = true;
        options.compression = rocksdb::kNoCompression;
        options.bottommost_compression = rocksdb::kNoCompression;
        options.use_direct_reads = true;
        options.use_direct_io_for_flush_and_compaction = true;
        options.write_buffer_size = budget / writers / 2;
        options.max_write_buffer_number = static_cast<int>(writers * 2);
        options.min_write_buffer_number_to_merge = 1;
        options.write_buffer_manager = std::make_shared<rocksdb::WriteBufferManager>(budget, nullptr, true);
        options.max_background_flushes = 2;
        options.max_background_compactions = 2;
        options.max_subcompactions = 4;
        table.no_block_cache = true;
        table.block_size = 4096;
        table.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10, false));
        result.pipeline_budget = budget;
        if (production) {
            // Restore the recorded meta_direct_microcache reference. These are
            // the RocksDB settings, not settings derived from Axiom's budget.
            options.write_buffer_manager.reset();
            result.pipeline_budget = 0;
            options.write_buffer_size = 128ull << 20;
            options.max_write_buffer_number = 8;
            options.max_background_flushes = -1;
            options.max_background_compactions = -1;
            options.max_background_jobs = 16;
            options.max_subcompactions = 4;
            options.level0_file_num_compaction_trigger = 4;
            options.level0_slowdown_writes_trigger = 20;
            options.level0_stop_writes_trigger = 30;
            options.num_levels = 8;
            options.max_bytes_for_level_multiplier = 8;
            options.target_file_size_base = 128ull << 20;
            options.max_bytes_for_level_base = 1024ull << 20;
            options.level_compaction_dynamic_level_bytes = true;
            options.enable_pipelined_write = true;
            options.allow_concurrent_memtable_write = true;
            options.write_thread_max_yield_usec = 500;
            options.write_thread_slow_yield_usec = 3;
            options.bytes_per_sync = 1ull << 20;
            options.wal_bytes_per_sync = 0;
            options.max_open_files = -1;
            result.cache_bytes = 65536;
            table.no_block_cache = false;
            table.block_cache = rocksdb::NewLRUCache(result.cache_bytes);
            table.cache_index_and_filter_blocks = false;
            table.block_align = true;
        }
        options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table));
        return result;
    }
    SnapshotEngine(const std::string& path, const Settings& settings) : fill_cache_(settings.production) {
        rocksdb::DB* raw = nullptr;
        Check(Convert(rocksdb::DB::Open(settings.options, path, &raw)));
        db_.reset(raw);
    }
    static Json Configuration(const Settings& settings) {
        const auto& o = settings.options;
        const auto& t = settings.table;
        Dl_info allocation{};
        const bool jemalloc = dladdr(reinterpret_cast<void*>(&std::malloc), &allocation) &&
            allocation.dli_fname && std::string(allocation.dli_fname).find("jemalloc") != std::string::npos;
        return {{"engine", "rocksdb"}, {"engine_version", std::to_string(ROCKSDB_MAJOR) + "." +
            std::to_string(ROCKSDB_MINOR) + "." + std::to_string(ROCKSDB_PATCH)},
            {"engine_timing_instrumentation", false}, {"allocator", jemalloc ? "jemalloc" : "other"},
            {"compression", o.compression == rocksdb::kNoCompression ? "none" : "other"},
            {"bottommost_compression", o.bottommost_compression == rocksdb::kNoCompression ? "none" : "other"},
            {"storage_backend", "directory"}, {"storage_path", ""},
            {"direct_reads", o.use_direct_reads},
            {"direct_flush_compaction", o.use_direct_io_for_flush_and_compaction},
            {"wal", "off"}, {"cache_bytes", settings.cache_bytes},
            {"foreground_fill_cache", settings.production},
            {"write_buffer_bytes", o.write_buffer_size}, {"max_write_buffers", o.max_write_buffer_number},
            {"min_write_buffers_to_merge", o.min_write_buffer_number_to_merge},
            {"memtable_bytes", settings.pipeline_budget},
            {"write_buffer_manager", bool(o.write_buffer_manager)},
            {"table_block_bytes", t.block_size}, {"block_align", t.block_align},
            {"no_block_cache", t.no_block_cache}, {"cache_index_and_filter_blocks", t.cache_index_and_filter_blocks},
            {"bloom_bits_per_key", 10}, {"compaction_style", int(o.compaction_style)},
            {"flush_threads", o.max_background_flushes}, {"compaction_threads", o.max_background_compactions},
            {"background_jobs", o.max_background_jobs}, {"merge_partitions", o.max_subcompactions},
            {"l0_compaction_trigger", o.level0_file_num_compaction_trigger},
            {"l0_slowdown_trigger", o.level0_slowdown_writes_trigger}, {"l0_stop_trigger", o.level0_stop_writes_trigger},
            {"levels", o.num_levels}, {"level_multiplier", o.max_bytes_for_level_multiplier},
            {"target_file_size_bytes", o.target_file_size_base}, {"level_base_bytes", o.max_bytes_for_level_base},
            {"dynamic_level_bytes", o.level_compaction_dynamic_level_bytes},
            {"pipelined_write", o.enable_pipelined_write}, {"concurrent_memtable_write", o.allow_concurrent_memtable_write},
            {"write_thread_max_yield_usec", o.write_thread_max_yield_usec},
            {"write_thread_slow_yield_usec", o.write_thread_slow_yield_usec},
            {"bytes_per_sync", o.bytes_per_sync}, {"wal_bytes_per_sync", o.wal_bytes_per_sync},
            {"max_open_files", o.max_open_files}};
    }
    static void CheckStorage(const Settings&, bool) {}
    uint64_t DiskBytes() {
        uint64_t result = 0;
        for (const auto& file : std::filesystem::recursive_directory_iterator(db_->GetName()))
            if (file.is_regular_file()) result += file.file_size();
        return result;
    }
    uint64_t SSTBytes() {
        uint64_t result = 0;
        Require(db_->GetIntProperty(rocksdb::DB::Properties::kTotalSstFilesSize, &result), "SST size unavailable");
        return result;
    }
    axiom::Status Put(const axiom::WriteOptions&, axiom::Slice key, axiom::Slice value) {
        return Convert(db_->Put(Writes(), Bytes(key), Bytes(value)));
    }
    axiom::Status Delete(const axiom::WriteOptions&, axiom::Slice key) {
        return Convert(db_->Delete(Writes(), Bytes(key)));
    }
    axiom::Status DeleteRange(axiom::Slice first, axiom::Slice last) {
        return Convert(db_->DeleteRange(Writes(), db_->DefaultColumnFamily(), Bytes(first), Bytes(last)));
    }
    void ForceFlush() {
        rocksdb::FlushOptions options; options.wait = true;
        Check(Convert(db_->Flush(options)));
    }
    std::shared_ptr<const rocksdb::Snapshot> GetSnapshot() {
        const auto* snapshot = db_->GetSnapshot();
        Require(snapshot != nullptr, "RocksDB snapshot unavailable");
        return {snapshot, [db = db_.get()](const rocksdb::Snapshot* value) { db->ReleaseSnapshot(value); }};
    }
    axiom::Status Get(const ReadOptions& read, axiom::Slice key, std::vector<uint8_t>* value) {
        rocksdb::PinnableSlice pinned;
        const auto status = db_->Get(Reads(read), db_->DefaultColumnFamily(), Bytes(key), &pinned);
        Copy(status, pinned, *value);
        return Convert(status);
    }
    axiom::Status MultiGet(const ReadOptions& read, const axiom::Slice* keys, size_t count,
                          std::vector<uint8_t>* values, axiom::Status* statuses) {
        if (count > 64) return axiom::Status::InvalidArgument("workload batch exceeds 64 keys");
        std::array<rocksdb::Slice, 64> native_keys;
        std::array<rocksdb::PinnableSlice, 64> native_values;
        std::array<rocksdb::Status, 64> native_statuses;
        for (size_t i = 0; i < count; ++i) native_keys[i] = Bytes(keys[i]);
        db_->MultiGet(Reads(read), db_->DefaultColumnFamily(), count, native_keys.data(),
                      native_values.data(), native_statuses.data(), false);
        for (size_t i = 0; i < count; ++i) {
            Copy(native_statuses[i], native_values[i], values[i]);
            statuses[i] = Convert(native_statuses[i]);
        }
        return {};
    }
    std::unique_ptr<axiom::Iterator> NewIterator(const ReadOptions& read) {
        return std::make_unique<Cursor>(read, db_->NewIterator(Reads(read)));
    }
    bool GetIntProperty(const char* property, uint64_t* value) {
        Require(std::string(property) == "axiom.num-snapshots", "unknown shared property");
        return db_->GetIntProperty(rocksdb::DB::Properties::kNumSnapshots, value);
    }
    Json Resources() {
        Json result;
        for (const auto& property : {
             std::pair<const char*, const char*>{"snapshots", "rocksdb.num-snapshots"},
             {"memtable_bytes", "rocksdb.size-all-mem-tables"},
             {"table_reader_bytes", "rocksdb.estimate-table-readers-mem"},
             {"live_sst_bytes", "rocksdb.live-sst-files-size"},
             {"total_sst_bytes", "rocksdb.total-sst-files-size"},
             {"pending_compaction_bytes", "rocksdb.estimate-pending-compaction-bytes"},
             {"background_errors", "rocksdb.background-errors"}}) {
            uint64_t value = 0;
            Require(db_->GetIntProperty(property.second, &value), "RocksDB resource property unavailable");
            result[property.first] = value;
        }
        return result;
    }
private:
    static rocksdb::Slice Bytes(axiom::Slice value) { return {value.empty() ? "" : value.data(), value.size()}; }
    static axiom::Status Convert(const rocksdb::Status& status) {
        if (status.ok()) return {};
        if (status.IsNotFound()) return axiom::Status::NotFound();
        if (status.IsCorruption()) return axiom::Status::Corruption(status.ToString());
        if (status.IsInvalidArgument()) return axiom::Status::InvalidArgument(status.ToString());
        return axiom::Status::IOError(status.ToString());
    }
    static rocksdb::WriteOptions Writes() { rocksdb::WriteOptions options; options.disableWAL = true; return options; }
    rocksdb::ReadOptions Reads(const ReadOptions& read) const {
        rocksdb::ReadOptions options; options.snapshot = read.snapshot.get(); options.fill_cache = fill_cache_; return options;
    }
    static void Copy(const rocksdb::Status& status, const rocksdb::PinnableSlice& source,
                     std::vector<uint8_t>& destination) {
        destination.clear();
        if (status.ok() && !source.empty()) {
            const auto* begin = reinterpret_cast<const uint8_t*>(source.data());
            destination.assign(begin, begin + source.size());
        }
    }
    class Cursor final : public axiom::Iterator {
    public:
        Cursor(ReadOptions read, rocksdb::Iterator* iterator) : read_(std::move(read)), iterator_(iterator) {}
        void Seek(axiom::Slice key) override { iterator_->Seek(Bytes(key)); }
        void SeekForPrev(axiom::Slice key) override { iterator_->SeekForPrev(Bytes(key)); }
        void SeekToFirst() override { iterator_->SeekToFirst(); }
        void SeekToLast() override { iterator_->SeekToLast(); }
        void Next() override { iterator_->Next(); }
        void Prev() override { iterator_->Prev(); }
        bool Valid() const override { return iterator_->Valid(); }
        axiom::Slice key() const override { const auto value = iterator_->key(); return {value.data(), value.size()}; }
        axiom::Slice value() const override { const auto value = iterator_->value(); return {value.data(), value.size()}; }
        axiom::Status status() const override { return Convert(iterator_->status()); }
    private:
        ReadOptions read_; // Outlives the native iterator.
        std::unique_ptr<rocksdb::Iterator> iterator_;
    };
    std::unique_ptr<rocksdb::DB> db_;
    bool fill_cache_;
};
#else
class SnapshotEngine : public axiom::Database {
public:
    using ReadOptions = axiom::ReadOptions;
    using Settings = axiom::DatabaseConfig;
    static void RequireExisting(Settings& settings) { settings.create_if_missing = false; }
    SnapshotEngine(const std::string& path, const Settings& settings) : axiom::Database(settings), path_(path) {}
    static Json Configuration(const Settings& c) {
        return {{"engine", "axiom"}, {"engine_timing_instrumentation", bool(AXIOM_INSTRUMENT)},
            {"compression", "none"}, {"direct_reads", true}, {"direct_flush_compaction", true},
            {"allocator", axiom::GlibcChunkAccountingAvailable() ? "glibc" : "other"},
            {"storage_backend", c.storage.backend == axiom::storage::Backend::RawDevice ? "raw" : "directory"},
            {"storage_path", c.storage.path}, {"wal", c.disable_wal ? "off" : "on"},
            {"wal_max_bytes", c.wal_max_bytes_threshold}, {"wal_max_entries", c.wal_max_entries_threshold},
            {"write_buffer_bytes", c.max_memtable_size}, {"memtable_shards", c.num_memtables},
            {"adaptive_memtable_shards", c.adaptive_memtable_shards},
            {"memtable_bytes", c.memtable_pipeline_budget_bytes},
            {"resident_pipeline_bytes", c.resident_pipeline_budget_bytes},
            {"expected_entry_bytes", c.memtable_expected_entry_bytes},
            {"adaptive_memtable_bytes", c.max_adaptive_memtable_size},
            {"max_immutable_sets", c.max_immutable_memtable_sets},
            {"flush_slowdown_sets", c.flush_backlog_slowdown_sets}, {"flush_stop_sets", c.flush_backlog_stop_sets},
            {"delayed_write_bps", c.delayed_write_bytes_per_sec},
            {"flush_threads", c.num_flush_threads}, {"flush_sort_threads", c.num_flush_sort_threads},
            {"compaction_threads", c.num_compaction_threads}, {"merge_partitions", c.merge_partitions},
            {"size_tiered", c.size_tiered}, {"rolling_bottom", c.rolling_bottom},
            {"k_l0", c.k_l0}, {"k_general", c.k_general}, {"l0_max_generations", c.l0_max_generations},
            {"l0_full_speed_generations", c.l0_full_speed_generations},
            {"fused_l0_promotion", c.fused_l0_promotion}, {"coalesced_l0_flush", c.coalesced_l0_flush},
            {"routing_initial_bits", c.trlmap_bit_space_power}, {"routing_lookahead_bits", c.trlmap_lookahead_bits},
            {"routing_fill_target", c.trlmap_governor_fill_target}, {"routing_fpr_target", c.trlmap_governor_fpr},
            {"routing_poll_ms", c.trlmap_widen_poll_ms}, {"align_small_records", c.align_small_records},
            {"cache_bytes", c.page_cache_bytes}, {"cache_share_pipeline", c.page_cache_share_pipeline},
            {"cache_idle_tail_policy", int(c.page_cache_idle_tail_policy)},
            {"fold_idle_ms", c.fold_idle_ms}, {"fold_min_runs", c.fold_min_runs},
            {"fold_l0_min_runs", c.fold_l0_min_runs}, {"malloc_trim_interval_ms", c.malloc_trim_interval_ms}};
    }
    static void CheckStorage(const Settings& settings, bool fresh) {
        const auto require_existing = [&] {
            for (const char* name : {"layout.meta", "trlmap_layout.log"}) {
                std::error_code error;
                Require(axiom::storage::fs::is_regular_file(settings.data_directory + "/" + name, error) &&
                        !error, "existing workload database metadata is required");
            }
        };
        if (settings.storage.backend == axiom::storage::Backend::Directory) {
            if (!fresh) require_existing();
            return;
        }
        axiom::storage::Mount mount(settings.data_directory, settings.storage);
        const auto stats = mount.stats();
        Require(stats.capacity_bytes == 2199023255552ULL, "raw pool must be the established first 2 TiB");
        if (fresh) Require(stats.logical_bytes == 0, "raw pool contains an existing database");
        else require_existing();
    }
    uint64_t DiskBytes() {
        const auto stats = GetStorageStats();
        if (stats.capacity_bytes) return stats.allocated_bytes;
        uint64_t result = 0;
        for (const auto& file : std::filesystem::recursive_directory_iterator(path_))
            if (file.is_regular_file()) result += file.file_size();
        return result;
    }
    uint64_t SSTBytes() {
        uint64_t result = 0;
        for (const auto& file : axiom::storage::fs::directory_iterator(path_))
            if (file.is_regular_file() && file.path().extension() == ".sst") result += file.file_size();
        return result;
    }
    Json Resources() {
        const auto memory = GetTRLMap()->GetMemoryBreakdown();
        const auto metadata = axiom::GetBucketMetadataHeapStats();
        const auto tracked = axiom::GetTrackedHeapSnapshot();
        const auto reads = GetReadStats(); const auto scans = GetScanStats();
        const auto files = GetObsoleteFileStats(); uint64_t snapshots = 0;
        Require(GetIntProperty("axiom.num-snapshots", &snapshots), "snapshot count unavailable");
        const uint64_t bytes = memory.buffer_cap_bytes + memory.table_bytes + memory.seg_slack_bytes + memory.lock_bytes;
        const uint64_t entries = memory.entries - std::min(memory.entries, memory.duplicate_entries);
        Json result = {{"snapshots", snapshots}, {"routing_bytes_without_fences", bytes},
            {"metadata_heap_usable_bytes", metadata.current_usable_bytes},
            {"tracked_heap_usable_bytes", tracked.total.current_usable_bytes},
            {"glibc_chunk_accounting_available", tracked.glibc_chunk_bytes_available},
            {"physical_route_entries", memory.entries}, {"duplicate_route_entries", memory.duplicate_entries},
            {"migration_flips_during_walk", memory.mig_flips_walk}, {"gets", reads.gets},
            {"probes", reads.bucket_probes}, {"false_probes", reads.probe_fp}, {"stale_probes", reads.probe_stale},
            {"page_reads", reads.page_reads}, {"scan_waves", scans.waves}, {"obsolete_file_bytes", files.bytes},
            {"scan_tail_records", scans.memtable_tail_records},
            {"scan_tail_candidates", scans.memtable_tail_candidates},
            {"get_device_ops", reads.device_ops}, {"get_device_ns", reads.device_ns},
            {"scan_device_ops", scans.device_ops}, {"scan_device_ns", scans.device_ns},
            {"reclamation_errors", files.reclamation_errors}};
        const auto storage = GetStorageStats();
        if (storage.capacity_bytes) {
            result["pool_allocated_bytes"] = storage.allocated_bytes;
            result["pool_peak_allocated_bytes"] = storage.peak_allocated_bytes;
            result["pool_peak_occupied_bytes"] = storage.peak_occupied_bytes;
            result["pool_retired_pinned_bytes"] = storage.retired_pinned_bytes;
        }
        if (entries && memory.mig_flips_walk == 0) result["routing_bpe_without_fences"] = 8.0 * bytes / entries;
        return result;
    }
    static Settings BuildSettings(const std::string& path, size_t writers, uint64_t budget, bool production) {
        axiom::DatabaseConfig config;
        config.data_directory = path; config.disable_wal = true;
        config.size_tiered = true; config.rolling_bottom = true;
        config.num_memtables = writers; config.adaptive_memtable_shards = false;
        config.memtable_pipeline_budget_bytes = budget;
        config.max_memtable_size = budget / writers / 2;
        config.page_cache_bytes = 0; config.page_cache_share_pipeline = false;
        config.num_flush_threads = 2; config.num_flush_sort_threads = 2;
        config.num_compaction_threads = 2; config.merge_partitions = 4;
        config.trlmap_bit_space_power = 16; config.trlmap_governor_fpr = 0.01;
        if (production) {
            // Recorded x9lk3szy profile; never derive engine geometry from
            // workload dimensions. Any change requires explicit approval.
            config.storage = {axiom::storage::Backend::RawDevice, "/dev/nvme2n1"};
            config.num_memtables = 32; config.adaptive_memtable_shards = true;
            config.memtable_pipeline_budget_bytes = 637534208;
            config.max_memtable_size = 11960320;
            config.memtable_expected_entry_bytes = 128;
            config.max_immutable_memtable_sets = 4;
            config.num_flush_threads = 8; config.num_flush_sort_threads = 0;
            config.num_compaction_threads = 4; config.merge_partitions = 2;
            config.trlmap_bit_space_power = 24; config.trlmap_governor_fpr = 0.05;
            config.trlmap_governor_fill_target = 0.785;
            config.trlmap_widen_poll_ms = 100;
            config.align_small_records = true;
            config.page_cache_bytes = 65536; config.page_cache_share_pipeline = true;
            config.fold_idle_ms = 3000; config.fold_l0_min_runs = 1;
        }
        return config;
    }
private:
    std::string path_;
};
#endif
} // namespace
