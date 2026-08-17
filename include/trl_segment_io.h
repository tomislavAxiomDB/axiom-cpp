#pragma once

#include <string>
#include <system_error>

namespace axiom {

class TRLMap;

// Persist one completed SST's recovery witness.  The segment is taken from
// TRLMap exactly once, compressed, written, and fsync'd before the SST can be
// published as a live run.  This is used by both flush and compaction; neither
// caller replays the segment into the live map.
bool WriteSstableTrlSegment(TRLMap* trl_map,
                            const std::string& data_directory,
                            const std::string& segment_id,
                            int zstd_compression_level,
                            std::error_code& error);

}  // namespace axiom
