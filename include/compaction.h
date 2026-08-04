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
    // Restrict the output id to the output tier's low `output_tier_window` ids (0 = whole
    // range). The TRLMap level's valueBits mirrors that tier's current K_t, so an id
    // outside the window would be a route the value field cannot encode.
    uint32_t output_tier_window = 0,
    const std::function<void(const BucketMetadata&)>& on_output_registered = nullptr,
    // Arch v2 4e: TRLMap level slot (2*tier + generation half) this merge
    // consumed; reset wholesale after commit. -1 = no reset (trl_map null).
    int consumed_level_idx = -1,
    // 4f: second consumed slot (the growing bottom's resident) for the
    // deepest graded tier's combined consolidation. -1 = none.
    int consumed_level_idx2 = -1,
    // Invoked with the output bucket id immediately after allocation, BEFORE
    // any merging: lets the caller map pending-output -> input runs so reads
    // can redirect routes that already point at the (not yet readable) output.
    const std::function<void(const std::string&)>& on_output_allocated = nullptr,
    // P-way partitioned merge (docs/partitioned_merges.md): P workers merge
    // disjoint key ranges of the SAME merge concurrently into one output run.
    // Collapses to 1 when the inputs offer no usable splitters. 1 = classic
    // single-threaded merge, byte-identical output.
    int merge_partitions = 1,
    // EAGER SUPERSESSION (AXIOM_EAGER_SUPERSEDE=1 + non-null => active):
    // invoked at every output-sstable SEAL with a metadata union snapshot
    // covering all sealed content, after which the merge removes the sealed
    // batches' OLD-generation routes (seal -> publish -> remove; see
    // docs/eager_supersede_design.md). The callback must publish the snapshot
    // so reads resolve the new routes before the old ones disappear.
    const std::function<void(const BucketMetadata&)>& on_seal_publish = nullptr);

// First key of an sstable file (partition-splitter source; empty on error).
std::vector<uint8_t> SstableFirstKey(const std::string& sst_path);

// Sorted hash list of a run, read from its .trl segments -- NOT deduplicated;
// multiplicity must match the flush's per-key inserts (see the .cpp). Records
// carry their own width (leading byte) and store a TOP-bits prefix, so each is
// returned left-aligned with the unstored low bits ZERO -- exactly the form the
// routing and removal paths consume, since both read only the top
// K = bsp + lookaheadBits bits. Callers that compare against a freshly computed
// 64-bit hash must mask it to out_min_bits first (see TrlProbeMask).
//
// out_min_bits (optional) receives the NARROWEST width seen across the loaded
// segments, or 64 if none. Pass it to TRLMap::CheckSegmentHashWidth before using
// these hashes for removal: a width below the current K widens the alias net.
std::vector<uint64_t> LoadRunTrlHashes(const std::string& data_directory,
                                       const std::string& bucket_id,
                                       const std::vector<uint64_t>& sstable_ids,
                                       uint32_t* out_min_bits = nullptr);

// Mask a full 64-bit hash down to the top `bits`, matching how LoadRunTrlHashes
// returns stored hashes. For equality/binary_search against a loaded segment.
inline uint64_t TrlProbeMask(uint64_t hash, uint32_t bits) {
    if (bits == 0 || bits >= 64) return hash;
    return hash & ~((1ULL << (64u - bits)) - 1ULL);
}

}  // namespace axiom

#endif  // COMPACTION_H
