#include "checkpoint_image.h"
#include "database.h"
#include "file_number_allocator.h"
#include "physical_run_files.h"
#include "ttl_value.h"
#include "options_file.h"
#include <algorithm>
#include <fcntl.h>
#include <set>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
constexpr size_t kControlLimit = 64u << 20;
struct Fd {
    int value = -1;
    ~Fd() { if (value >= 0) storage::close(value); }
    Status Close() {
        const int fd = value; value = -1;
        return fd >= 0 && storage::close(fd) != 0 ? Status::FromError({errno, std::system_category()}) : Status{};
    }
};
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
Status Read(const std::string& path, std::vector<uint8_t>* bytes) {
    Fd file{storage::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (file.value < 0) return errno == ENOENT ? Status::NotFound(path) : Io();
    struct stat st{};
    if (storage::fstat(file.value, &st) != 0) return Io();
    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > static_cast<off_t>(kControlLimit))
        return Status::Corruption("invalid checkpoint control file size");
    bytes->resize(static_cast<size_t>(st.st_size));
    for (size_t at = 0; at < bytes->size();) {
        const auto n = storage::read(file.value, bytes->data() + at, bytes->size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? Status::Corruption("truncated checkpoint control file") : Io();
        at += static_cast<size_t>(n);
    }
    return file.Close();
}
Status WriteFile(const std::string& path, const std::vector<uint8_t>& bytes, bool exclusive = true) {
    Fd file{storage::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (exclusive ? O_EXCL : O_TRUNC), 0644)};
    if (file.value < 0) return Io();
    for (size_t at = 0; at < bytes.size();) {
        const auto n = storage::write(file.value, bytes.data() + at, bytes.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Io();
        at += static_cast<size_t>(n);
    }
    if (storage::fsync(file.value) != 0) return Io();
    return file.Close();
}
Status Sync(const std::string& path) {
    Fd directory{storage::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (directory.value < 0 || storage::fsync(directory.value) != 0) return Io();
    return directory.Close();
}
void Append(std::vector<uint8_t>& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
bool Name(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name != "CHECKPOINT" && name != "CHECKPOINT.pending" &&
        name.find_first_of("/\\") == std::string::npos && name.find('\0') == std::string::npos;
}
}

Status FileSetManifest::Save(const std::string& directory) const {
    std::vector<uint8_t> bytes{'A','X','C','K','P','T','0','1'}; Append(bytes, files.size());
    std::string previous;
    for (const auto& file : files) {
        if (!Name(file.name) || (!previous.empty() && file.name <= previous) ||
            bytes.size() > kControlLimit - 32 || file.name.size() > kControlLimit - bytes.size() - 32)
            return Status::InvalidArgument("invalid checkpoint manifest entry");
        Append(bytes, file.name.size()); Append(bytes, file.bytes); Append(bytes, file.checksum);
        bytes.insert(bytes.end(), file.name.begin(), file.name.end()); previous = file.name;
    }
    Append(bytes, XXH3_64bits(bytes.data(), bytes.size()));
    auto status = WriteFile(directory + "/CHECKPOINT.pending", bytes, false);
    if (status.ok() && storage::rename((directory + "/CHECKPOINT.pending").c_str(), (directory + "/CHECKPOINT").c_str()) != 0)
        status = Io();
    return status.ok() ? Sync(directory) : status;
}
Status FileSetManifest::Load(const std::string& directory, FileSetManifest* output) {
    if (!output || directory.empty() || directory.find('\0') != std::string::npos)
        return Status::InvalidArgument("invalid checkpoint path or output");
    std::error_code error;
    if (storage::fs::exists(directory + "/CHECKPOINT.pending", error)) return Status::Incomplete("checkpoint is not committed");
    if (error) return Status::FromError(error);
    std::vector<uint8_t> bytes; auto status = Read(directory + "/CHECKPOINT", &bytes);
    if (!status.ok()) return status;
    const auto number = [&](size_t offset) { return TtlValue::Read64(reinterpret_cast<const char*>(bytes.data() + offset)); };
    if (bytes.size() < 24 || std::memcmp(bytes.data(), "AXCKPT01", 8) ||
        number(bytes.size() - 8) != XXH3_64bits(bytes.data(), bytes.size() - 8))
        return Status::Corruption("invalid checkpoint manifest header");
    const uint64_t count = number(8);
    if (count > (bytes.size() - 24) / 25) return Status::Corruption("invalid checkpoint manifest count");
    FileSetManifest parsed; size_t pos = 16;
    for (uint64_t i = 0; i < count; ++i) {
        if (bytes.size() - pos < 32) return Status::Corruption("truncated checkpoint entry");
        const uint64_t length = number(pos); ExternalRun::File file;
        file.bytes = number(pos + 8); file.checksum = number(pos + 16); pos += 24;
        if (length > bytes.size() - pos - 8) return Status::Corruption("invalid checkpoint filename length");
        file.name.assign(reinterpret_cast<const char*>(bytes.data() + pos), static_cast<size_t>(length)); pos += static_cast<size_t>(length);
        if (!Name(file.name) || (!parsed.files.empty() && file.name <= parsed.files.back().name))
            return Status::Corruption("invalid checkpoint filename or order");
        parsed.files.push_back(std::move(file));
    }
    if (pos != bytes.size() - 8) return Status::Corruption("trailing checkpoint manifest bytes");
    *output = std::move(parsed); return {};
}
Status Checkpoint::Verify(const std::string& directory) {
    try {
        FileSetManifest manifest; auto status = FileSetManifest::Load(directory, &manifest);
        if (!status.ok()) return status;
        for (const auto& entry : storage::fs::directory_iterator(directory)) {
            const auto name = entry.path().filename().string();
            if (name == "CHECKPOINT") continue;
            const auto found = std::lower_bound(manifest.files.begin(), manifest.files.end(), name,
                [](const auto& file, const auto& key) { return file.name < key; });
            if (found == manifest.files.end() || found->name != name)
                return Status::Corruption("unlisted checkpoint file: " + name);
        }
        for (const auto& file : manifest.files) {
            ExternalRun::File actual; status = ExternalRun::Inspect(directory + "/" + file.name, &actual);
            if (!status.ok()) return status;
            if (actual.bytes != file.bytes || actual.checksum != file.checksum)
                return Status::Corruption("checkpoint file checksum mismatch: " + file.name);
        }
        return {};
    } catch (const std::bad_alloc&) { return Status::Busy("checkpoint verification allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}

Status CheckpointImage::ReadControl(const std::string& name, bool required) {
    Control control; control.name = name;
    const auto status = Read(source + "/" + name, &control.bytes);
    if (status.IsNotFound() && !required) return {};
    if (!status.ok()) return status;
    controls.push_back(std::move(control)); return {};
}

Status Database::CaptureCheckpoint(CheckpointImage* image) {
    std::unique_lock<std::mutex> manual(manual_compaction_mutex_);
    if (shutdown_flag_.load(std::memory_order_acquire)) return Status::ShutdownInProgress("database is closing");
    try {
        // The facade excludes writers but permits ordinary reads. Flushing
        // makes the copy independent of deferred WAL replay support.
        ForceFlush();
        {
            std::lock_guard<std::mutex> claim(compacting_mutex_);
            manual_compaction_active_.store(true, std::memory_order_release);
        }
        struct Resume {
            Database* db;
            ~Resume() {
                db->manual_compaction_active_.store(false, std::memory_order_release);
                db->compaction_cv_.notify_all(); db->flush_backlog_cv_.notify_all();
            }
        } resume{this};
        {
            std::unique_lock<std::mutex> wait(compaction_cv_mutex_);
            while (in_flight_compactions_.load(std::memory_order_acquire))
                compaction_cv_.wait_for(wait, std::chrono::milliseconds(10));
        }
        CheckpointImage captured; captured.source = config_.data_directory; captured.mount = storage_mount_;
        {
            std::shared_lock<std::shared_mutex> metadata(bucket_metadata_mutex_);
            captured.runs.reserve(bucket_metadata_.size());
            for (const auto& [bucket, md] : bucket_metadata_) { (void)bucket; captured.runs.push_back(md); }
        }
        // These immutable metadata owners pin exact physical SST/witness
        // incarnations. They do not lease recyclable bucket ids or stop merges.
        for (const auto& md : captured.runs) {
            const auto sequence = bucket_id_allocator_->GetRunSeqRange(md->bucket_number);
            if (!sequence) return Status::Corruption("checkpoint run has no committed identity");
            auto status = captured.ReadControl(RunMarkerName(static_cast<uint32_t>(md->bucket_number),
                sequence->first, sequence->second, md->file_number));
            if (status.ok()) status = captured.ReadControl(md->bucket_id + ".l0gen", bucket_id_allocator_->TierOfBucket(md->bucket_number) == 0);
            if (status.ok()) status = captured.ReadControl(md->bucket_id + ".rbind", false);
            if (!status.ok()) return status;
        }
        for (const char* name : {"layout.meta", "CFREGISTRY"}) {
            const auto status = captured.ReadControl(name); if (!status.ok()) return status;
        }
        // The server ownership record is immutable and bound to IDENTITY.
        // Capture it with the database so restored private families retain
        // their owner; ordinary databases do not have this optional sidecar.
        for (const char* name : {FileNumberAllocator::kStateFile, "IDENTITY", "SERVER_IDENTITY", "CURRENT_OPTIONS"}) {
            const auto status = captured.ReadControl(name, false); if (!status.ok()) return status;
        }
        std::string options_file;
        auto options_status = CurrentOptionsFile(captured.source, &options_file);
        if (options_status.ok()) {
            options_status = captured.ReadControl(options_file);
            if (!options_status.ok()) return options_status;
        } else if (!options_status.IsNotFound()) return options_status;
        captured.controls.push_back({"trlmap_layout.log", trl_map_->CaptureLayoutRecord()});
        if (captured.controls.back().bytes.empty()) return Status::Corruption("checkpoint has no routing layout");
        *image = std::move(captured); return {};
    } catch (const std::bad_alloc&) { return Status::Busy("checkpoint capture allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
      catch (const std::exception& error) { return Status::Corruption(error.what()); }
}

Status CheckpointImage::Write(const std::string& directory, CheckpointInfo* info,
                             const std::function<void(const char*)>& hook,
                             const ImmutableWriter& immutable_writer) const {
    if (info) *info = {};
    if (directory.empty() || directory.find('\0') != std::string::npos) return Status::InvalidArgument("invalid checkpoint destination");
    try {
        std::error_code error;
        if (!storage::fs::create_directories(directory, error))
            return error ? Status::FromError(error) : Status::InvalidArgument("checkpoint destination already exists");
        auto status = WriteFile(directory + "/CHECKPOINT.pending", {});
        if (status.ok()) status = Sync(directory);
        if (!status.ok()) return status;
        CheckpointInfo result; FileSetManifest manifest; std::set<std::string> inspected;
        if (hook) hook("captured");
        for (const auto& control : controls) {
            status = WriteFile(directory + "/" + control.name, control.bytes);
            if (!status.ok()) return status;
            result.copied_bytes += control.bytes.size();
        }
        for (const auto& md : runs) {
            if (const auto ec = md->save_runmeta_atomic(directory)) return Status::FromError(ec);
            for (auto sst : md->sstable_ids) {
                const auto source_sst = SstablePath(source, md->bucket_id, sst, md->file_number);
                for (const auto& from : {source_sst, source_sst.substr(0, source_sst.size() - 4) + ".trl"}) {
                    ExternalRun::File file; file.name = storage::fs::path(from).filename().string();
                    const auto to = directory + "/" + file.name;
                    if (immutable_writer) {
                        status = immutable_writer(from, to, &file, &result);
                    } else if (storage::link(from.c_str(), to.c_str()) == 0) {
                        ++result.linked_files; status = ExternalRun::Inspect(to, &file);
                    } else {
                        if (errno != EXDEV && errno != EOPNOTSUPP && errno != EPERM && errno != EMLINK) return Io();
                        status = ExternalRun::CopyAndInspect(from, to, &file); result.copied_bytes += file.bytes;
                    }
                    if (!status.ok()) return status;
                    inspected.insert(file.name); manifest.files.push_back(std::move(file));
                }
            }
        }
        for (const auto& entry : storage::fs::directory_iterator(directory)) {
            ExternalRun::File file; file.name = entry.path().filename().string();
            if (file.name == "CHECKPOINT.pending" || inspected.count(file.name)) continue;
            status = ExternalRun::Inspect(entry.path().string(), &file);
            if (!status.ok()) return status;
            manifest.files.push_back(std::move(file));
        }
        std::sort(manifest.files.begin(), manifest.files.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        if (hook) hook("before_commit");
        if (const char* crash = std::getenv("AXIOM_CRASH_CHECKPOINT_BEFORE_COMMIT"); crash && crash[0] == '1') _exit(87);
        status = manifest.Save(directory);
        if (status.ok()) {
            result.files = manifest.files.size(); if (info) *info = result;
            if (const char* crash = std::getenv("AXIOM_CRASH_CHECKPOINT_AFTER_COMMIT"); crash && crash[0] == '1') _exit(87);
        }
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("checkpoint copy allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
      catch (const std::exception& error) { return Status::IOError(error.what()); }
}
} // namespace axiom
