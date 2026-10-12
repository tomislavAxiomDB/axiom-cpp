#include "axiom/backup.h"
#include "axiom/db.h"
#include "checkpoint_image.h"
#include "database_identity.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <set>
#include <sys/file.h>
#include <unistd.h>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
struct Fd {
    int value = -1;
    ~Fd() { if (value >= 0) storage::close(value); }
};
struct RepositoryLock {
    Fd file;
    Status status;
    explicit RepositoryLock(const std::string& root) {
        file.value = storage::open((root + "/LOCK").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file.value < 0) { status = Io(); return; }
        if (storage::IsPoolFd(file.value)) { status = Status::NotSupported("backup repository requires Directory storage"); return; }
        if (::flock(file.value, LOCK_EX | LOCK_NB) != 0)
            status = errno == EWOULDBLOCK ? Status::Busy("backup repository is in use") : Io();
    }
};
Status Sync(const std::string& directory) {
    Fd fd{storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    return fd.value < 0 || storage::fsync(fd.value) != 0 ? Io() : Status{};
}
template<class Function> Status Guard(Function&& function) {
    try { return function(); }
    catch (const std::bad_alloc&) { return Status::Busy("backup allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
    catch (const std::exception& error) { return Status::IOError(error.what()); }
}
bool ValidPath(const std::string& path) { return !path.empty() && path.find('\0') == std::string::npos; }
Status ReserveId(const std::string& root, uint64_t* id) {
    // Fixed on-disk record: magic, next id, checksum. Reserve before publishing
    // any backup, so deleting the newest backup can never recycle its id.
    std::array<uint8_t, 24> bytes{'A','X','B','K','I','D','0','1'};
    Fd input{storage::open((root + "/SEQUENCE").c_str(), O_RDONLY | O_CLOEXEC)};
    uint64_t next = 1;
    const auto decode = [&](size_t offset) {
        uint64_t value = 0;
        for (size_t i = 0; i < 8; ++i) value |= uint64_t{bytes[offset + i]} << (i * 8);
        return value;
    };
    if (input.value >= 0) {
        struct stat st{};
        if (storage::fstat(input.value, &st) != 0) return Io();
        if (st.st_size != static_cast<off_t>(bytes.size())) return Status::Corruption("invalid backup sequence length");
        for (size_t at = 0; at < bytes.size();) {
            const auto n = storage::read(input.value, bytes.data() + at, bytes.size() - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n ? Io() : Status::Corruption("truncated backup sequence");
            at += static_cast<size_t>(n);
        }
        if (std::memcmp(bytes.data(), "AXBKID01", 8) || decode(16) != XXH3_64bits(bytes.data(), 16))
            return Status::Corruption("invalid backup sequence checksum");
        next = decode(8);
    } else {
        if (errno != ENOENT) return Io();
        if (!std::filesystem::is_empty(root + "/backups")) return Status::Corruption("missing backup sequence");
    }
    if (!next || next == UINT64_MAX) return Status::InvalidArgument("backup ids exhausted");
    for (size_t i = 0; i < 8; ++i) bytes[8 + i] = static_cast<uint8_t>((next + 1) >> (i * 8));
    const auto checksum = XXH3_64bits(bytes.data(), 16);
    for (size_t i = 0; i < 8; ++i) bytes[16 + i] = static_cast<uint8_t>(checksum >> (i * 8));
    const auto temporary = root + "/SEQUENCE.tmp";
    Fd output{storage::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644)};
    if (output.value < 0) return Io();
    for (size_t at = 0; at < bytes.size();) {
        const auto n = storage::write(output.value, bytes.data() + at, bytes.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Io();
        at += static_cast<size_t>(n);
    }
    if (storage::fsync(output.value) != 0 || storage::rename(temporary.c_str(), (root + "/SEQUENCE").c_str()) != 0) return Io();
    auto status = Sync(root); if (status.ok()) *id = next;
    return status;
}
bool ParseId(const std::string& name, uint64_t* id) {
    const auto result = std::from_chars(name.data(), name.data() + name.size(), *id);
    return result.ec == std::errc{} && result.ptr == name.data() + name.size() &&
        *id && name == std::to_string(*id);
}
Status List(const std::string& root, std::vector<BackupInfo>* backups) {
    std::vector<BackupInfo> found;
    for (const auto& entry : std::filesystem::directory_iterator(root + "/backups")) {
        BackupInfo info;
        if (!ParseId(entry.path().filename().string(), &info.id) || !entry.is_directory() || entry.is_symlink())
            return Status::Corruption("invalid backup directory entry");
        FileSetManifest manifest;
        auto status = FileSetManifest::Load(entry.path().string(), &manifest);
        if (!status.ok()) return status;
        info.files = manifest.files.size();
        for (const auto& file : manifest.files) {
            if (UINT64_MAX - info.bytes < file.bytes) return Status::Corruption("backup size overflow");
            info.bytes += file.bytes;
        }
        found.push_back(info);
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    *backups = std::move(found); return {};
}
std::string ObjectName(const std::string& identity, const ExternalRun::File& file) {
    char checksum[17];
    std::snprintf(checksum, sizeof(checksum), "%016llx", static_cast<unsigned long long>(file.checksum));
    return identity + "-" + file.name + "-" + std::to_string(file.bytes) + "-" + checksum;
}
Status CheckObject(const std::string& path, const ExternalRun::File& expected) {
    ExternalRun::File actual;
    auto status = ExternalRun::Inspect(path, &actual);
    if (status.ok() && (actual.bytes != expected.bytes || actual.checksum != expected.checksum))
        status = Status::Corruption("backup object checksum mismatch: " + expected.name);
    return status;
}
bool Immutable(const std::string& name) {
    const auto extension = std::filesystem::path(name).extension();
    return extension == ".sst" || extension == ".trl";
}
struct PendingDirectory {
    std::string path;
    bool owned = false;
    ~PendingDirectory() {
        if (owned) { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    }
};
}
struct BackupEngine::Impl {
    std::string root;
    std::function<void(const char*)> hook;
};
BackupEngine::BackupEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BackupEngine::~BackupEngine() = default;
void BackupEngine::SetTestHook(std::function<void(const char*)> hook) { impl_->hook = std::move(hook); }
Status BackupEngine::Open(const std::string& directory, std::unique_ptr<BackupEngine>* result) {
    if (!result || !ValidPath(directory)) return Status::InvalidArgument("invalid backup repository or output");
    return Guard([&]() -> Status {
        storage::fs::create_directories(directory);
        Fd root{storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        if (root.value < 0) return Io();
        if (storage::IsPoolFd(root.value)) return Status::NotSupported("backup repository requires Directory storage");
        // Reject an existing database/checkpoint before creating even LOCK:
        // adding an unlisted file would invalidate its sealed manifest.
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            const auto name = entry.path().filename().string();
            if (name != "LOCK" && name != "backups" && name != "objects" && name != "pending" &&
                name != "SEQUENCE" && name != "SEQUENCE.tmp")
                return Status::InvalidArgument("directory contains files outside the backup repository");
            if (entry.is_symlink()) return Status::Corruption("backup repository contains a symbolic link");
        }
        RepositoryLock lock(directory); if (!lock.status.ok()) return lock.status;
        std::filesystem::create_directories(directory + "/backups");
        std::filesystem::create_directories(directory + "/objects");
        auto status = Sync(directory); if (!status.ok()) return status;
        auto impl = std::make_unique<Impl>(); impl->root = std::filesystem::absolute(directory).lexically_normal().string();
        *result = std::unique_ptr<BackupEngine>(new BackupEngine(std::move(impl)));
        return {};
    });
}
Status BackupEngine::CreateNewBackup(DB& db, BackupCreateInfo* info) {
    if (info) *info = {};
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); if (!lock.status.ok()) return lock.status;
        std::vector<BackupInfo> backups;
        auto status = List(impl_->root, &backups); if (!status.ok()) return status;
        BackupCreateInfo created;
        status = ReserveId(impl_->root, &created.backup.id); if (!status.ok()) return status;
        if (!backups.empty() && created.backup.id <= backups.back().id) return Status::Corruption("stale backup sequence");
        CheckpointImage image; std::function<void(const char*)> checkpoint_hook;
        status = db.CaptureCheckpointImage(&image, &checkpoint_hook); if (!status.ok()) return status;
        std::string identity;
        // Read from the pinned capture, never from mutable source metadata.
        for (const auto& control : image.controls) if (control.name == "IDENTITY") {
            if (control.bytes.size() != 33) return Status::Corruption("invalid captured database identity");
            identity.assign(reinterpret_cast<const char*>(control.bytes.data()), 32);
        }
        if (identity.empty() || identity.find_first_not_of("0123456789abcdef") != std::string::npos)
            return Status::Corruption("backup capture has no valid database identity");
        PendingDirectory pending{impl_->root + "/pending"};
        // Only unpublished data is removed, while holding the repository lock.
        std::filesystem::remove_all(pending.path); pending.owned = true;
        CheckpointInfo copied;
        const auto writer = [&](const std::string& from, const std::string& to,
                                ExternalRun::File* file, CheckpointInfo* counts) -> Status {
            auto result = ExternalRun::Inspect(from, file); if (!result.ok()) return result;
            const auto object = impl_->root + "/objects/" + ObjectName(identity, *file);
            if (std::filesystem::exists(object)) {
                result = CheckObject(object, *file); if (!result.ok()) return result;
                ++created.reused_files; created.reused_bytes += file->bytes;
            } else {
                const auto temporary = impl_->root + "/objects/pending";
                std::filesystem::remove(temporary);
                result = ExternalRun::Copy(from, temporary, *file); if (!result.ok()) return result;
                // Durable private object first; manifests can never reference
                // an unfinished copy. Source files are never repository links.
                if (storage::rename(temporary.c_str(), object.c_str()) != 0) return Io();
                result = Sync(impl_->root + "/objects"); if (!result.ok()) return result;
                counts->copied_bytes += file->bytes;
            }
            if (storage::link(object.c_str(), to.c_str()) != 0) return Io();
            ++counts->linked_files; return {};
        };
        const auto hook = [&](const char* phase) {
            if (checkpoint_hook) checkpoint_hook(phase);
            if (impl_->hook) impl_->hook(phase);
        };
        status = image.Write(pending.path, &copied, hook, writer); if (!status.ok()) return status;
        FileSetManifest manifest;
        status = FileSetManifest::Load(pending.path, &manifest); if (!status.ok()) return status;
        created.backup.files = manifest.files.size();
        for (const auto& file : manifest.files) created.backup.bytes += file.bytes;
        // copied_bytes includes regenerated run metadata as well as controls.
        created.copied_bytes = created.backup.bytes - created.reused_bytes;
        if (impl_->hook) impl_->hook("before_publish");
        const auto destination = impl_->root + "/backups/" + std::to_string(created.backup.id);
        if (storage::rename(pending.path.c_str(), destination.c_str()) != 0) return Io();
        pending.owned = false;
        status = Sync(impl_->root + "/backups");
        if (status.ok()) status = Sync(impl_->root);
        if (!status.ok()) return status; // publication may have happened; enumerate before retry
        if (info) *info = created;
        if (impl_->hook) impl_->hook("published");
        return {};
    });
}
Status BackupEngine::GetBackupInfo(std::vector<BackupInfo>* backups) const {
    if (!backups) return Status::InvalidArgument("null backup list output");
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); return lock.status.ok() ? List(impl_->root, backups) : lock.status;
    });
}
Status BackupEngine::VerifyBackup(uint64_t id) const {
    if (!id) return Status::InvalidArgument("invalid backup id");
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); if (!lock.status.ok()) return lock.status;
        return Checkpoint::Verify(impl_->root + "/backups/" + std::to_string(id));
    });
}
Status BackupEngine::RestoreDBFromBackup(uint64_t id, const std::string& directory) const {
    if (!id || !ValidPath(directory)) return Status::InvalidArgument("invalid backup id or restore destination");
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); if (!lock.status.ok()) return lock.status;
        const auto source = impl_->root + "/backups/" + std::to_string(id);
        FileSetManifest manifest; auto status = FileSetManifest::Load(source, &manifest);
        if (!status.ok()) return status;
        const auto destination = std::filesystem::weakly_canonical(directory).string();
        const auto repository = std::filesystem::weakly_canonical(impl_->root).string();
        if (destination == repository || destination.compare(0, repository.size() + 1, repository + "/") == 0)
            return Status::InvalidArgument("restore destination is inside the backup repository");
        for (const auto& entry : std::filesystem::directory_iterator(source)) {
            const auto name = entry.path().filename().string();
            if (entry.is_symlink() || !entry.is_regular_file()) return Status::Corruption("invalid backup file type");
            if (name == "CHECKPOINT") continue;
            const auto found = std::lower_bound(manifest.files.begin(), manifest.files.end(), name,
                [](const auto& file, const auto& key) { return file.name < key; });
            if (found == manifest.files.end() || found->name != name) return Status::Corruption("unlisted backup file");
        }
        if (!storage::fs::create_directories(directory)) return Status::InvalidArgument("restore destination already exists");
        {
            Fd pending{storage::open((directory + "/CHECKPOINT.pending").c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644)};
            if (pending.value < 0 || storage::fsync(pending.value) != 0) return Io();
        }
        status = Sync(directory); if (!status.ok()) return status;
        for (const auto& file : manifest.files) {
            status = ExternalRun::Copy(source + "/" + file.name, directory + "/" + file.name, file);
            if (!status.ok()) return status;
        }
        return manifest.Save(directory);
    });
}
Status BackupEngine::DeleteBackup(uint64_t id) {
    if (!id) return Status::InvalidArgument("invalid backup id");
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); if (!lock.status.ok()) return lock.status;
        const auto source = impl_->root + "/backups/" + std::to_string(id);
        if (!std::filesystem::exists(source)) return Status::NotFound("backup id");
        const auto retired = impl_->root + "/pending";
        std::filesystem::remove_all(retired);
        if (storage::rename(source.c_str(), retired.c_str()) != 0) return Io();
        auto status = Sync(impl_->root + "/backups");
        if (status.ok()) status = Sync(impl_->root);
        if (!status.ok()) return status;
        std::filesystem::remove_all(retired); return Sync(impl_->root);
    });
}
Status BackupEngine::GarbageCollect() {
    return Guard([&]() -> Status {
        RepositoryLock lock(impl_->root); if (!lock.status.ok()) return lock.status;
        // Validate every manifest before reclaiming anything. Missing/corrupt
        // metadata must never turn referenced data into apparent garbage.
        std::vector<BackupInfo> backups;
        auto status = List(impl_->root, &backups); if (!status.ok()) return status;
        std::set<std::string> referenced;
        for (const auto& backup : backups) {
            const auto directory = impl_->root + "/backups/" + std::to_string(backup.id);
            std::string identity; status = ReadDatabaseIdentity(directory, &identity); if (!status.ok()) return status;
            FileSetManifest manifest; status = FileSetManifest::Load(directory, &manifest); if (!status.ok()) return status;
            for (const auto& file : manifest.files) if (Immutable(file.name))
                referenced.insert(ObjectName(identity, file));
        }
        std::filesystem::remove_all(impl_->root + "/pending");
        for (const auto& object : std::filesystem::directory_iterator(impl_->root + "/objects"))
            if (!referenced.count(object.path().filename().string())) std::filesystem::remove(object.path());
        status = Sync(impl_->root + "/objects");
        return status.ok() ? Sync(impl_->root) : status;
    });
}
}
