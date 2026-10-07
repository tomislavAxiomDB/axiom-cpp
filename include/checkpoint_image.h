#pragma once
#include "axiom/checkpoint.h"
#include "bucket_metadata.h"
#include "external_run.h"
#include "storage_io.h"
#include <functional>

namespace axiom {
struct FileSetManifest {
    std::vector<ExternalRun::File> files;
    Status Save(const std::string& directory) const;
    static Status Load(const std::string& directory, FileSetManifest* output);
};
struct CheckpointImage {
    using ImmutableWriter = std::function<Status(const std::string&, const std::string&,
                                                ExternalRun::File*, CheckpointInfo*)>;
    struct Control { std::string name; std::vector<uint8_t> bytes; };
    std::string source;
    std::shared_ptr<storage::Mount> mount;
    std::vector<std::shared_ptr<const BucketMetadata>> runs;
    std::vector<Control> controls;
    Status ReadControl(const std::string& name, bool required = true);
    Status Write(const std::string& directory, CheckpointInfo* info,
                 const std::function<void(const char*)>& hook = {},
                 const ImmutableWriter& immutable_writer = {}) const;
};
} // namespace axiom
