#pragma once

#include "bucket_metadata.h"

namespace axiom {

// Shared flush/compaction durability boundary: stream the compatibility
// images, then publish the authoritative checksummed run image atomically.
// Call only after every referenced SST and recovery witness is durable.
bool WriteRunMetaFilesAtomic(const std::string& data_directory,
                             const std::string& bucket_id,
                             const BucketMetadata& metadata,
                             std::error_code& error);

}  // namespace axiom
