#pragma once

#include "flush.h"

namespace axiom {
class PhaseTrace;

// Try four, then two borrowed lexicographic ranges after the existing snapshot
// sort. Four uses half-sized per-lane buffers: total write-buffer capacity is
// unchanged from two. Extra lane controls/fence workspaces and assembly must
// each fit the removed 512 KiB staging plus the caller's live set reservation.
// Both choices share exactly one 8N hash array and one SST witness workspace.
// A false selected flag means no output/state changed and the caller should
// use its serial path. Once selected, failure must not retry over partial SSTs.
std::optional<BucketMetadata> FlushSortedRanges(
    const std::vector<MemtableSnapshot>& snapshots, size_t record_count,
    uint64_t input_bytes, size_t max_key_length, const std::string& bucket_id,
    const std::string& data_directory, size_t pages_before_flush,
    size_t chunk_num_pages, int zstd_compression_level, TRLMap* trl_map,
    FlushSortExecutor& executor, bool align_small_records, PhaseTrace& trace,
    FlushProfileStats& profile, bool& selected, std::error_code& error,
    size_t reserved_workspace_bytes = 0);

}  // namespace axiom
