#pragma once

#include "axiom/sst_file_writer.h"
#include "bucket_metadata.h"
#include <vector>

namespace axiom {
struct ExternalRun {
    struct File { std::string name; uint64_t bytes = 0, checksum = 0; };
    uint32_t family = 0;
    uint64_t ttl_seconds = 0;
    ExternalFileInfo info;
    std::vector<File> files;
    Status Save(const std::string& directory) const;
    static Status Load(const std::string& directory, ExternalRun* output);
    static Status Inspect(const std::string& path, File* file);
    // Copy and checksum in one bounded pass. Destination must not exist.
    static Status Copy(const std::string& source, const std::string& destination, const File& expected);
    static Status CopyAndInspect(const std::string& source, const std::string& destination, File* actual);
};

// Private, verified copy. Its lifetime never owns the caller's source files.
struct PreparedExternalRun {
    std::string directory;
    ExternalRun manifest;
    BucketMetadata metadata;
    uint64_t file_number = 0;
    ~PreparedExternalRun();
};
} // namespace axiom
