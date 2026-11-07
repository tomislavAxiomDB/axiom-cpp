#pragma once

#include <string>
#include <system_error>

namespace axiom {

class TRLMap;
class IoRetryContext;

// Persist one completed SST's recovery witness.  The segment is taken from
// TRLMap exactly once, compressed, written, and fsync'd before the SST can be
// published as a live run.  This is used by both flush and compaction; neither
// caller replays the segment into the live map.
// A checked failure after taking the witness terminalizes its owner and throws
// IoShutdownError before callers join sibling work. A bound map's owner takes
// precedence for diagnostics/policy; parallel callers explicitly supply their
// joined invocation owner. If distinct, that invocation is also terminalized
// before sibling drains. Without either, the helper uses a local owner and
// never poisons an unrelated ambient database. A null map remains a no-op.
bool WriteSstableTrlSegment(TRLMap* trl_map,
                            const std::string& data_directory,
                            const std::string& segment_id,
                            int zstd_compression_level,
                            std::error_code& error,
                            IoRetryContext* standalone_owner = nullptr);

}  // namespace axiom
