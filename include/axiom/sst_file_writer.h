#pragma once

#include "axiom/clock.h"
#include "axiom/slice.h"
#include "axiom/status.h"
#include <functional>
#include <string>
#include <vector>

namespace axiom {
struct SstFileOptions {
    uint32_t column_family_id = 0;
    uint64_t ttl_seconds = 0;
    std::shared_ptr<const Clock> clock;
    size_t range_tombstone_byte_limit = 1u << 20;
};
struct ExternalFileInfo {
    uint64_t point_records = 0, range_tombstones = 0, data_bytes = 0;
};

class SstFileWriter {
public:
    struct Record {
        enum class Type { kPut, kDelete, kDeleteRange };
        Type type = Type::kPut;
        Slice key, value; // DeleteRange's value is its exclusive end key.
    };
    // Source yields strictly increasing user keys. Borrowed bytes survive
    // until its next invocation. Set end=true for EOF; errors abort the file.
    using Source = std::function<Status(Record* record, bool* end)>;
    // Creates a new bundle on the selected storage mount (directory or pool),
    // containing native SSTs, metadata
    // and full-width routing witnesses. No DB or live routing map is needed.
    // A completed bundle has a checksummed EXTERNAL manifest; a failed write
    // leaves an uncommitted directory for inspection and is never ingestible.
    static Status Write(const SstFileOptions& options, const std::string& directory,
                        const Source& source, ExternalFileInfo* info = nullptr);
    // The same bundle from several sources written concurrently: each source
    // yields strictly increasing keys, and every key of one source orders
    // before every key of the next (a range tombstone counts up to its end).
    static Status WriteParallel(const SstFileOptions& options, const std::string& directory,
                                const std::vector<Source>& sources, ExternalFileInfo* info = nullptr);
};
} // namespace axiom
