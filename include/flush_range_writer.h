#pragma once

#include "bucket_metadata.h"
#include "memtable.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace axiom {

struct FlushSnapshotRange {
    size_t begin = 0;
    size_t end = 0;
};

struct SortedInputRecord {
    MemSpan key, value;
    uint64_t sequence = 0;
    RecordType type = RecordType::kPut;
};

struct FlushRangeWriteOptions {
    // Borrowed immutable snapshots and one half-open range per shard. The
    // coordinator must put every copy of an equal key in the same range lane.
    const std::vector<MemtableSnapshot>* snapshots = nullptr;
    const std::vector<FlushSnapshotRange>* ranges = nullptr;
    // Offline sorted input, mutually exclusive with snapshots/ranges. Bytes
    // survive until the next invocation. False with no error means EOF.
    // The streaming specialization validates strictly increasing keys and
    // buffers witness hashes for one existing-size SST only.
    std::function<bool(SortedInputRecord&, std::error_code&)> next_record;
    std::string bucket_id;
    uint64_t file_number = 0;
    std::string data_directory;
    uint64_t first_sstable_id = 0;
    uint64_t sstable_id_limit = 0;  // Exclusive, pre-reserved, disjoint per lane.
    size_t pages_before_flush = 16;
    size_t chunk_num_pages = 1024;
    int zstd_compression_level = 3;
    bool align_small_records = false;
    uint32_t record_format = kLegacyRecordFormat;
    uint64_t record_base_seq = 0;
    uint64_t record_max_seq = 0;
    RangeTombstoneImage::Ptr range_tombstones;
    // Optional immutable snapshot plan. Inputs must order equal keys by
    // descending sequence. Null preserves ordinary latest-only production.
    const VersionRetention* retention = nullptr;

    // Disjoint slice of the coordinator's existing whole-flush hash storage.
    // Only emitted winners consume entries. No per-SST hash copy/cache exists.
    uint64_t* hashes = nullptr;
    size_t hash_capacity = 0;
    // Called synchronously after the SST's writes drain and fsync succeeds,
    // before its fd is closed or its ID advances. Includes only records whose
    // encoding BEGINS in this SST, not continuation bytes from a previous SST.
    // Empty continuation-only/header-only SSTs still receive a zero-count call.
    // The callback must not retain or modify the borrowed hash span.
    std::function<bool(const std::string&, const uint64_t*, size_t,
                       std::error_code&)> persist_witness;
    // Optional handoff for the FINAL SST of ordinary borrowed-snapshot input.
    // Called after drain/fsync/close, with the same record-start hash span. Acceptance
    // permits the worker to return, not publication: the outer caller must keep
    // hashes immutable and join persistence before exposing routes/metadata.
    // Intermediate SSTs and streaming-local hashes always use persist_witness.
    std::function<bool(const std::string&, const uint64_t*, size_t,
                       std::error_code&)> submit_final_witness;
};

struct FlushRangeWriteTelemetry {
    uint64_t records = 0;
    uint64_t bytes_submitted = 0;
    // Loop plus final drain/fence/SST/witness seal, excluding initial setup.
    uint64_t produce_ns = 0;
    uint64_t primary_cpu_ns = 0;
    bool primary_cpu_valid = false;
    uint64_t page_acquire_ns = 0;
    uint64_t writer_depth_max = 0;    // largest adaptive outstanding-write limit
    uint64_t writer_depth_final = 0;  // limit at the end of the lane
    uint64_t page_drain_ns = 0;
    uint64_t fence_encode_ns = 0;
    uint64_t sstable_fsync_ns = 0;
    uint64_t witness_ns = 0;
};

struct FlushRangeWriteResult {
    FlushRangeWriteResult() = default;
    FlushRangeWriteResult(FlushRangeWriteResult&&) = default;
    FlushRangeWriteResult& operator=(FlushRangeWriteResult&&) = default;
    FlushRangeWriteResult(const FlushRangeWriteResult&) = delete;
    FlushRangeWriteResult& operator=(const FlushRangeWriteResult&) = delete;
    // PRIVATE, not directly publishable: chunk coordinates and bitmap use
    // zero-based LOCAL output slots. SST IDs remain physical. The coordinator
    // rebases by prior lanes' actual SST count*16384 (NOT physical filename ID)
    // and stitches this metadata before publication.
    // sstable_ids also enumerates files opened before any failed return, so
    // the coordinator can remove an uncommitted lane without scanning paths.
    BucketMetadata metadata;
    MemSpan first_key;
    MemSpan last_key;
    // Only streaming inputs need owned boundary bytes. Ordinary flushes keep
    // their existing arena-backed, zero-copy boundary spans.
    std::vector<uint8_t> owned_first_key, owned_last_key;
    size_t hash_count = 0;
    FlushRangeWriteTelemetry telemetry;
};

// Exactly two AsyncPageWriter buffers. No TRL mutation, canonical metadata
// file, allocation of record-sized pointer/hash workspace, or snapshot copy.
// Empty ranges succeed without creating files. Arenas must outlive the result's
// borrowed key spans. All asynchronous writes finish before any return/throw;
// allocation, callback and system_error exceptions are translated to error.
bool WriteFlushRange(const FlushRangeWriteOptions& options,
                     FlushRangeWriteResult* result, std::error_code& error);

// Concatenate lane results, each holding records in ascending key order and
// together strictly ordered, into one run's metadata. Lane chunk and bitmap
// coordinates are local slots, rebased by the prior lanes' SST count * 16384;
// fence payloads are moved, not rebuilt, and one separator joins each pair of
// lanes. Consumes the lanes' metadata. The caller sets bucket identity.
bool StitchFlushRangeLanes(FlushRangeWriteResult* results, size_t lanes,
                           BucketMetadata* stitched, std::error_code& error);

}  // namespace axiom
