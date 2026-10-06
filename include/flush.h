#ifndef FLUSH_H
#define FLUSH_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <system_error>
#include <optional>
#include "memtable.h"
#include "bucket_metadata.h"

namespace axiom {

// Forward declaration
class TRLMap;
class FlushSortExecutor;

// Aggregate structural accounting for memtable flushes. Timings are summed
// wall time across concurrent flushes; record/SST/chunk counts make the number
// of full-data passes and per-file durability boundaries explicit.
struct FlushProfileStats {
    uint64_t flushes = 0;
    uint64_t successful_flushes = 0;
    uint64_t records_snapshotted = 0;
    uint64_t records_emitted = 0;
    uint64_t sstables_emitted = 0;
    uint64_t chunks_emitted = 0;
    uint64_t total_ns = 0;
    uint64_t snapshot_sort_ns = 0;
    uint64_t page_acquire_ns = 0;
    uint64_t page_drain_ns = 0;
    uint64_t route_batch_ns = 0;
    uint64_t route_witness_ns = 0;
    uint64_t fence_encode_ns = 0;
    uint64_t sstable_fsync_ns = 0;
    uint64_t metadata_fsync_ns = 0;
    uint64_t trl_segment_ns = 0;
};

FlushProfileStats GetFlushProfileStats();

// Flush one or more memtables to disk, performing k-way merge
// Writes sorted pages and metadata files based on bucket_id
// data_directory: Directory where SSTable files should be written
// pages_before_flush: Number of complete pages to accumulate before flushing (default: 17)
// chunk_num_pages: Number of valid pages per chunk for fence pointer indexing (default: 1024)
// zstd_compression_level: Zstd compression level for chunk separators (default: 3, range: 1-22)
// error: Output parameter set to success on completion, error code on failure
// Returns: BucketMetadata object if flush succeeds, std::nullopt on error
std::optional<BucketMetadata> FlushMemtables(const std::vector<Memtable*>& memtables,
                                               const std::string& bucket_id,
                                               const std::string& data_directory,
                                               size_t pages_before_flush,
                                               size_t chunk_num_pages,
                                               int zstd_compression_level,
                                               TRLMap* trl_map,
                                               std::error_code& error,
                                               FlushSortExecutor* sort_executor = nullptr,
                                               bool align_small_records = false,
                                               size_t reserved_workspace_bytes = 0,
                                               uint32_t record_format = kLegacyRecordFormat,
                                               uint64_t file_number = 0,
                                               const VersionRetention* retention = nullptr);

// Write accumulated pages to disk
// pages_already_written: Number of pages already written to the file (for seeking to append position)
// ovp_acc: Pointer to accumulator for valid pages bitmap (output_valid_pages)
// opl_acc: Pointer to accumulator for prefix lengths bitmap (output_prefix_lengths)
void WriteOutPages(const std::vector<uint8_t>& output_buffer,
                   const std::vector<std::vector<uint8_t>>& output_keys,
                   const std::vector<uint64_t>& output_key_pages,
                   const std::string& block_file_path,
                   const std::string& meta_file_path,
                   size_t pages_already_written,
                   std::vector<uint8_t>* ovp_acc,
                   std::vector<uint8_t>* opl_acc);

} // namespace axiom

#endif // FLUSH_H
