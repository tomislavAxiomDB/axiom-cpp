#pragma once
#include "axiom/status.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axiom {
class DB;
struct BackupInfo {
    uint64_t id = 0, files = 0, bytes = 0;
};
struct BackupCreateInfo {
    BackupInfo backup;
    uint64_t copied_bytes = 0, reused_files = 0, reused_bytes = 0;
};
class BackupEngine {
public:
    // Repository is a Directory backend. Concurrent operations (including
    // other processes) return Busy rather than race publication or retention.
    static Status Open(const std::string& directory, std::unique_ptr<BackupEngine>* result);
    ~BackupEngine();
    BackupEngine(const BackupEngine&) = delete;
    BackupEngine& operator=(const BackupEngine&) = delete;
    Status CreateNewBackup(DB& db, BackupCreateInfo* info = nullptr);
    Status GetBackupInfo(std::vector<BackupInfo>* backups) const;
    Status VerifyBackup(uint64_t id) const;
    // Never overwrites a destination. Restored files are private copies; using
    // the restored database cannot mutate the repository or another restore.
    Status RestoreDBFromBackup(uint64_t id, const std::string& directory) const;
    Status DeleteBackup(uint64_t id);
    // Reclaims unreferenced immutable objects and abandoned pending backups.
    Status GarbageCollect();
private:
    friend struct BackupTestPeer;
    struct Impl;
    explicit BackupEngine(std::unique_ptr<Impl> impl);
    void SetTestHook(std::function<void(const char*)> hook);
    std::unique_ptr<Impl> impl_;
};
}
