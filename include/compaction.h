#ifndef COMPACTION_H
#define COMPACTION_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <system_error>
#include <optional>
#include "bucket_metadata.h"

namespace axiom {

class TRLMap;
class BucketIdAllocator;

// K-way merge of sorted runs and write a single new run (same format as flush).
// Gets output bucket ID from allocator before merging; on success, frees input run IDs
// and registers the new run, then deletes input run files.
//
// data_directory:        Directory for input and output runs
// input_bucket_ids:      One or more bucket IDs to merge (each = one run = one vpmeta + N SSTs)
// bucket_id_allocator:   Allocator; will allocate output ID up front and update on success
// pages_before_flush:    Same as flush
// chunk_num_pages:       Same as flush
// zstd_compression_level: Same as flush (e.g. 1–22)
// trl_map:               Optional; if non-null, updated for the new run
// error:                 Set on failure
// output_tier:           If >= 0, allocate the output bucket ID from this tier's range
//                        (size-tiered compaction); -1 = any free ID (legacy behavior)
// on_output_registered:  Optional; invoked with the output run's metadata after the output
//                        marker is registered but BEFORE input markers/files are removed.
//                        Lets the caller publish the output run (e.g. into its in-memory
//                        bucket metadata map) so readers never observe a window where
//                        neither inputs nor output are visible.
//
// Returns: BucketMetadata for the new run on success, std::nullopt on error.
std::optional<BucketMetadata> CompactRuns(
    const std::string& data_directory,
    const std::vector<std::string>& input_bucket_ids,
    BucketIdAllocator* bucket_id_allocator,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    TRLMap* trl_map,
    std::error_code& error,
    int output_tier = -1,
    const std::function<void(const BucketMetadata&)>& on_output_registered = nullptr);

// Supersede-time TRL reclamation. When a run is committed into tier T, its keys
// supersede any copy of those keys sitting in a STRICTLY DEEPER tier (> T):
// data flows downward and merges keep the winner, so a shallower copy is always
// the newer write for any given key. Those deeper runs are not merge inputs, so
// their stale TRL entries would otherwise survive until each merges out. This
// pass removes them at arrival: intersect the new run's full-hash .trl segments
// with each deeper run's segments and remove one entry instance per (hash,
// deeper bucket) match. Membership by full 64-bit hash makes each removal
// provably keyed to a real superseded copy; deduplicated hash lists cap removal
// at one instance per run, so an entry aliased by a colliding live key survives
// on its own instance. Same-tier runs are NEVER passed here — their per-key
// recency is ambiguous (run-level min/max_seq cannot order two runs per key).
// Files that fail to open, decompress, or that carry narrower legacy records
// contribute nothing — a missed removal only defers reclamation to that run's
// own merge.
// prior_runs: (bucket_id, sstable_ids) of complete runs in strictly-deeper tiers.
// Sorted, deduplicated full-hash list of a run, read from its .trl segments.
// Records narrower than 64 bits are ignored. Exposed for forensics/tests.
std::vector<uint64_t> LoadRunTrlHashes(const std::string& data_directory,
                                       const std::string& bucket_id,
                                       const std::vector<uint64_t>& sstable_ids);

void SupersedeStaleEntries(
    TRLMap* trl_map,
    const std::string& data_directory,
    const std::string& output_bucket_id,
    const std::vector<uint64_t>& output_sstable_ids,
    const std::vector<std::pair<std::string, std::vector<uint64_t>>>& prior_runs);

}  // namespace axiom

#endif  // COMPACTION_H
