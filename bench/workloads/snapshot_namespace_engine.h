#pragma once
#include "snapshot_engine.h"

#ifdef AXIOM_WORKLOAD_ROCKSDB
#error The shared-pool adapter is only for Axiom; RocksDB uses its existing adapter.
#endif

namespace {
// Own the raw pool outside the database, as SemanticEngine does. Base-class
// destruction closes the database before unregistering the enclosing mount.
class SnapshotNamespaceMount {
protected:
    explicit SnapshotNamespaceMount(const SnapshotEngine::Settings& settings) {
        if (settings.storage.backend != axiom::storage::Backend::Directory)
            mount_ = std::make_unique<axiom::storage::Mount>(Root(settings), settings.storage);
    }
    static std::string Root(const SnapshotEngine::Settings& settings) {
        const std::filesystem::path child(settings.data_directory);
        Require(child.is_absolute() && child.lexically_normal() == child &&
                child.has_filename() && child.parent_path() != "/",
                "snapshot workload requires an absolute child namespace");
        return child.parent_path().string();
    }
    static SnapshotEngine::Settings MountedSettings(SnapshotEngine::Settings settings) {
        // All file operations still resolve through the enclosing pool mount.
        // This suppresses only a second, overlapping mount in Database.
        settings.storage = {};
        return settings;
    }
    std::unique_ptr<axiom::storage::Mount> mount_;
};

class SnapshotNamespaceEngine final : private SnapshotNamespaceMount, public SnapshotEngine {
public:
    SnapshotNamespaceEngine(const std::string& path, const Settings& settings)
        : SnapshotNamespaceMount(settings), SnapshotEngine(path, MountedSettings(settings)) {}

    static void CheckStorage(const Settings& settings, bool fresh) {
        if (settings.storage.backend == axiom::storage::Backend::Directory) {
            SnapshotEngine::CheckStorage(settings, fresh);
            return;
        }
        const auto root = Root(settings);
        if (settings.storage.backend == axiom::storage::Backend::RawDevice) {
            // Reuse the established raw geometry and root-metadata checks.
            // The new child, rather than the retained root, must be absent.
            auto retained = settings;
            retained.data_directory = root;
            SnapshotEngine::CheckStorage(retained, false);
        }
        axiom::storage::Mount mount(root, settings.storage);
        for (const char* name : {"layout.meta", "trlmap_layout.log"})
            Require(axiom::storage::fs::is_regular_file(root + "/" + name),
                    "retained snapshot root metadata missing");
        if (fresh) {
            Require(!axiom::storage::fs::exists(settings.data_directory),
                    "snapshot workload namespace already exists");
        } else {
            for (const char* name : {"layout.meta", "trlmap_layout.log"})
                Require(axiom::storage::fs::is_regular_file(settings.data_directory + "/" + name),
                        "snapshot workload namespace metadata missing");
        }
    }
    uint64_t DiskBytes() {
        return mount_ ? mount_->stats().allocated_bytes : SnapshotEngine::DiskBytes();
    }
    Json Resources() {
        auto result = SnapshotEngine::Resources();
        if (mount_) {
            const auto pool = mount_->stats();
            result["shared_pool_allocated_bytes"] = pool.allocated_bytes;
            result["shared_pool_peak_allocated_bytes"] = pool.peak_allocated_bytes;
            result["shared_pool_capacity_bytes"] = pool.capacity_bytes;
            result["disk_bytes_scope"] = "shared pool including retained databases";
        }
        return result;
    }
};
} // namespace
