#ifndef COMPACTION_H
#define COMPACTION_H

#include <cstddef>
#include <cstdint>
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
    std::error_code& error);

}  // namespace axiom

#endif  // COMPACTION_H
