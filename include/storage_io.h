#pragma once

// Axiom's logical-file boundary. Directory mode forwards to POSIX unchanged.
// Pool mode stores every database file (including WALs and recovery witnesses)
// inside one fixed-size, prewritten file or exclusively opened block device.
// Diagnostic files outside the registered logical root remain host files.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <streambuf>
#include <string>
#include <system_error>
#include <vector>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include "diagnostic.h"

namespace axiom::storage {

enum class Backend { Directory, PrewrittenFile, RawDevice };
struct Options {
    Backend backend = Backend::Directory;
    std::string path;
};

struct PoolStats {
    uint64_t capacity_bytes = 0;
    uint64_t usable_bytes = 0;
    uint64_t allocated_bytes = 0;
    // Exact allocation-event maximum since this Mount opened. Includes all
    // reserved payload extents (WAL, scratch, compaction overlap and retired
    // reader pins), not just named/live files. Reopen starts at recovered live
    // allocation; this diagnostic is deliberately not persisted in the catalog.
    uint64_t peak_allocated_bytes = 0;
    // Fixed catalog/superblock and alignment reservation, excluded above.
    uint64_t reserved_bytes = 0;
    uint64_t peak_occupied_bytes = 0; // peak_allocated_bytes + reserved_bytes
    uint64_t retired_pinned_bytes = 0;
    uint64_t logical_bytes = 0;
    uint64_t files = 0;
    uint64_t allocator_bytes = 0;
    uint64_t catalog_commits = 0;
    uint64_t catalog_checkpoints = 0;
    // Optional write-through partial-page carries owned by open descriptions.
    // Never serve reads/Get; aggregate live payload across ALL pools <= 1 MiB.
    uint64_t write_tail_bytes = 0;
};

class Mount {
public:
    Mount(const std::string& logical_root, const Options& options);
    ~Mount();
    // Physical metadata/checkpoint pins may retain this mount after Database
    // destruction. Keep the sink alive independently; borrow no DB counter.
    // Bind during construction, before publishing any physical-file owner.
    void SetLogger(std::shared_ptr<Logger> logger) noexcept { diagnostics_.Own(std::move(logger)); }
    Mount(const Mount&) = delete;
    Mount& operator=(const Mount&) = delete;
    PoolStats stats() const;
    void sync(); // explicit durability boundary; propagates failure to caller
    // Read-only backing-device capability, not a queue-depth setting. Zero
    // means the filesystem/device does not expose a block transfer limit.
    size_t max_transfer_bytes() const { return max_transfer_bytes_; }
private:
    DiagnosticOwner diagnostics_;
    struct State;
    std::unique_ptr<State> state_;
    size_t max_transfer_bytes_ = 0;
};

// Cold-path capability capture for a file/reader/writer owner. Resolves pool
// logical names to their physical device; never use this discovery per I/O.
size_t MaxTransferBytesForPath(const std::string& logical_path);

// Explicit administrative operations; never called implicitly by Database.
// CreatePrewrittenFile uses O_EXCL and fully writes the capacity before format.
// FormatExisting requires an exact canonical-path confirmation, never resizes
// its target, and refuses mounted/busy devices via an exclusive block open.
void CreatePrewrittenFile(const std::string& path, uint64_t bytes);
// A nonzero capacity bounds a raw pool to the device's prefix; bytes outside
// that prefix are never allocated. The physical device is never resized.
void FormatExisting(const Options& options, const std::string& confirm_destroy,
                    uint64_t raw_capacity_bytes = 0);

// Virtual descriptors occupy a separate range and retain their inode after
// unlink/rename. Callers must drain async I/O before close, just as with POSIX.
int open(const char* path, int flags, mode_t mode = 0644);
int close(int fd);
int dup(int fd);
ssize_t read(int fd, void* data, size_t bytes);
ssize_t write(int fd, const void* data, size_t bytes);
ssize_t pread(int fd, void* data, size_t bytes, off_t offset);
ssize_t pwrite(int fd, const void* data, size_t bytes, off_t offset);
off_t lseek(int fd, off_t offset, int whence);
int fsync(int fd);
// Internal append-only durability boundary. The caller owns a stable descriptor
// and promises that complete(context) settles every write in [0, end), returning
// an errno value on failure. Pool mode may prepare/write a PRIVATE catalog body
// before completion; its publishing header and both durability obligations still
// follow completed data. end must be page aligned. No logical EOF/validity is
// advanced by preparation. Completion runs exactly once, including error paths.
int fsync_after_append(int fd, uint64_t end, int (*complete)(void*) noexcept,
                       void* context);
int fdatasync(int fd);
int fstat(int fd, struct stat* result);
int stat(const char* path, struct stat* result);
int statvfs(const char* path, struct statvfs* result);
int unlink(const char* path);
int rename(const char* from, const char* to);
// Immutable-file sharing is supported only between Directory paths. Pool/raw
// callers receive EXDEV and can copy through the ordinary descriptor API.
int link(const char* from, const char* to);
int ftruncate(int fd, off_t size);
int sync_file_range(int fd, off_t offset, off_t bytes, unsigned flags);
int posix_fadvise(int fd, off_t offset, off_t bytes, int advice);

struct ReadExtent {
    int fd = -1;
    off_t offset = 0;
    size_t bytes = 0;
    bool zero = false; // unwritten logical pages: synthesize, never read stale LBAs
};
// Translate ONE contiguous extent, clipped at logical EOF. No data I/O, global
// registry lock, or buffer allocation. The logical fd pins the physical extent
// until the caller has harvested its completion and closed that fd.
bool MapRead(int fd, off_t offset, size_t bytes, ReadExtent& result);
bool IsPoolFd(int fd) noexcept;

namespace fs {
using path = std::filesystem::path;
using filesystem_error = std::filesystem::filesystem_error;
using space_info = std::filesystem::space_info;
bool exists(const path&, std::error_code&);
bool exists(const path&);
bool is_regular_file(const path&, std::error_code&);
bool is_regular_file(const path&);
bool is_directory(const path&, std::error_code&);
bool is_directory(const path&);
bool create_directory(const path&, std::error_code&);
bool create_directory(const path&);
bool create_directories(const path&, std::error_code&);
bool create_directories(const path&);
bool remove(const path&, std::error_code&);
bool remove(const path&);
void rename(const path&, const path&, std::error_code&);
void rename(const path&, const path&);
uintmax_t file_size(const path&, std::error_code&);
uintmax_t file_size(const path&);
space_info space(const path&, std::error_code&);
space_info space(const path&);

class directory_entry {
public:
    explicit directory_entry(fs::path value) : path_(std::move(value)) {}
    explicit directory_entry(const std::filesystem::directory_entry& value)
        : path_(value.path()), native_(value) {}
    const fs::path& path() const { return path_; }
    bool is_regular_file() const { return native_ ? native_->is_regular_file() : fs::is_regular_file(path_); }
    bool is_regular_file(std::error_code& ec) const { return native_ ? native_->is_regular_file(ec) : fs::is_regular_file(path_, ec); }
    bool is_directory() const { return native_ ? native_->is_directory() : fs::is_directory(path_); }
    uintmax_t file_size() const { return native_ ? native_->file_size() : fs::file_size(path_); }
    uintmax_t file_size(std::error_code& ec) const { return native_ ? native_->file_size(ec) : fs::file_size(path_, ec); }
private:
    fs::path path_;
    // Preserve native directory_entry's cached d_type. Re-statting a vanished
    // temporary file would turn a harmless concurrent rename into an exception.
    std::optional<std::filesystem::directory_entry> native_;
};
// Directory scans are cold namespace operations. Snapshot names so callers may
// safely retire files while iterating, without holding the catalog mutex.
class directory_iterator {
public:
    directory_iterator() = default;
    explicit directory_iterator(const path&);
    directory_iterator(const path&, std::error_code&);
    // Snapshot direct children whose basenames start with filename_prefix.
    // Pool catalogs seek their ordered name range instead of materializing
    // unrelated files. Empty prefixes retain ordinary directory iteration.
    directory_iterator(const path&, const std::string& filename_prefix,
                       std::error_code&);
    auto begin() const { return entries_.begin(); }
    auto end() const { return entries_.end(); }
private:
    std::vector<directory_entry> entries_;
};
}  // namespace fs

// Small buffered metadata streams using the same descriptor boundary. Their
// buffers are independent of the optional database page cache. No SST data is
// cached here; bulk SST paths continue to use aligned direct I/O.
class FileBuffer : public std::streambuf {
public:
    FileBuffer() = default;
    ~FileBuffer() override;
    bool open(const fs::path&, std::ios::openmode);
    bool close();
    bool is_open() const { return fd_ >= 0; }
protected:
    int_type underflow() override;
    int_type overflow(int_type ch = traits_type::eof()) override;
    std::streamsize xsputn(const char*, std::streamsize) override;
    int sync() override;
    pos_type seekoff(off_type, std::ios::seekdir, std::ios::openmode) override;
    pos_type seekpos(pos_type, std::ios::openmode) override;
private:
    int fd_ = -1;
    char input_[8192];
    char output_[8192];
};
class ifstream : public std::istream {
public:
    ifstream() : std::istream(&buffer_) {}
    explicit ifstream(const fs::path& p, std::ios::openmode m = std::ios::in) : ifstream() { open(p, m); }
    void open(const fs::path& p, std::ios::openmode m = std::ios::in) { clear(); if (!buffer_.open(p, m | std::ios::in)) setstate(std::ios::failbit); }
    void close() { if (!buffer_.close()) setstate(std::ios::failbit); }
    bool is_open() const { return buffer_.is_open(); }
private:
    FileBuffer buffer_;
};
class ofstream : public std::ostream {
public:
    ofstream() : std::ostream(&buffer_) {}
    explicit ofstream(const fs::path& p, std::ios::openmode m = std::ios::out) : ofstream() { open(p, m); }
    void open(const fs::path& p, std::ios::openmode m = std::ios::out) { clear(); if (!buffer_.open(p, m | std::ios::out)) setstate(std::ios::failbit); }
    void close() { if (!buffer_.close()) setstate(std::ios::failbit); }
    bool is_open() const { return buffer_.is_open(); }
private:
    FileBuffer buffer_;
};

}  // namespace axiom::storage
