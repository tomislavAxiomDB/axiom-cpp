#pragma once
// Standalone cold-record research fixture. This is not Axiom's file format,
// routing index, transactional engine, WAL or durability protocol.
// O_DIRECT bypasses the OS data cache; it does not bypass a device's cache.

#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include <xxhash.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace exactkeys::research {

class DiskKeyStore {
public:
    static constexpr size_t kPageBytes = 4096;
    static constexpr size_t kMaxKeyBytes = 4096;
    static constexpr size_t kValueBytes = 128;
    static constexpr size_t kBufferBytes = 2 * kPageBytes;
    struct Counters {
        uint64_t read_ops = 0, read_bytes = 0;
        uint64_t write_ops = 0, write_bytes = 0;
        uint64_t sync_ops = 0;
    };

    // hash_bits=0 deliberately places all keys in one collision bucket for
    // correctness fixtures. Representative runs must use the default 64 bits.
    explicit DiskKeyStore(std::string path, unsigned hash_bits = 64)
        : path_(std::move(path)), hash_bits_(hash_bits) {
        if (path_.empty() || hash_bits_ > 64)
            throw std::invalid_argument("invalid cold-store path/hash width");
        const int allocation = ::posix_memalign(&buffer_, kPageBytes, kBufferBytes);
        if (allocation)
            throw std::system_error(allocation, std::generic_category(), "allocate aligned cold-store buffer");
        fd_ = ::open(path_.c_str(), O_DIRECT | O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) {
            const int error = errno;
            ::free(buffer_); buffer_ = nullptr;
            throw std::system_error(error, std::generic_category(), "exclusive cold-store create: " + path_);
        }
        struct stat identity {};
        if (::fstat(fd_, &identity) != 0 || !S_ISREG(identity.st_mode)) {
            const int error = errno ? errno : EINVAL;
            ::close(fd_); fd_ = -1; ::free(buffer_); buffer_ = nullptr;
            throw std::system_error(error, std::generic_category(), "cold store requires a new regular file");
        }
        device_ = identity.st_dev;
        inode_ = identity.st_ino;
    }

    DiskKeyStore(const DiskKeyStore&) = delete;
    DiskKeyStore& operator=(const DiskKeyStore&) = delete;
    DiskKeyStore(DiskKeyStore&&) = delete;
    DiskKeyStore& operator=(DiskKeyStore&&) = delete;
    ~DiskKeyStore() {
        if (fd_ >= 0) ::close(fd_);
        ::free(buffer_);
        // File deletion is explicit. Never remove an arbitrary path here.
    }

    void Load(const std::vector<std::string>& keys, uint64_t seq = 0) {
        RequireOpen();
        if (loaded_ || !routes_.empty() || end_offset_)
            throw std::logic_error("cold store Load is permitted exactly once before writes");
        std::vector<size_t> order(keys.size());
        std::iota(order.begin(), order.end(), size_t{0});
        for (const auto& key : keys) CheckKey(key);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return keys[a] < keys[b]; });
        for (size_t i = 1; i < order.size(); ++i)
            if (keys[order[i - 1]] == keys[order[i]])
                throw std::invalid_argument("duplicate initial cold-store key");
        routes_.reserve(keys.size());
        loaded_ = true;
        // The temporary sort permutation is discarded; no full key remains in
        // routing metadata. Initial records are physically sorted by key bytes.
        for (size_t id : order) Append(keys[id], true, seq, false);
        std::sort(routes_.begin(), routes_.end(), RouteLess);
        Sync();
    }

    bool Get(std::string_view key) {
        RequireOpen(); CheckKey(key);
        const auto match = Find(key);
        return match != routes_.end() && HeaderFromBuffer().present != 0;
    }

    void Set(std::string_view key, bool present, uint64_t seq) {
        RequireOpen(); CheckKey(key);
        loaded_ = true;
        const auto match = Find(key);
        if (match == routes_.end()) {
            Append(key, present, seq, true);
        } else {
            // Find read and verified the entire actual record. Only the first
            // aligned page changes; subsequent key/payload pages remain intact.
            Header header = HeaderFromBuffer();
            header.present = present ? 1u : 0u;
            header.sequence = seq;
            std::memcpy(buffer_, &header, sizeof(header));
            Write(match->offset, kPageBytes);
        }
        Sync();
    }

    std::vector<std::string> ScanPresent() {
        RequireOpen();
        std::vector<size_t> order(routes_.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return routes_[a].offset < routes_[b].offset;
        });
        std::vector<std::string> keys;
        for (size_t id : order) {
            const Header header = ReadRecord(routes_[id]);
            if (header.present)
                keys.emplace_back(static_cast<const char*>(buffer_) + sizeof(Header), header.key_bytes);
        }
        std::sort(keys.begin(), keys.end());
        return keys;
    }

    void ResetCounters() noexcept { counters_ = {}; }
    Counters counters() const noexcept { return counters_; }
    // Includes the object, path storage, route capacity and aligned I/O buffer.
    // Scan/Load permutations and returned materialized keys are transient caller
    // or operation costs, not retained routing state.
    size_t router_memory_requested() const noexcept {
        return sizeof(*this) + path_.capacity() + 1 + routes_.capacity() * sizeof(Route) + kBufferBytes;
    }
    size_t router_entries() const noexcept { return routes_.size(); }
    uint64_t file_bytes() const noexcept { return end_offset_; }
    unsigned hash_bits() const noexcept { return hash_bits_; }
    const std::string& path() const noexcept { return path_; }

    void Close() {
        if (fd_ < 0) return;
        const int descriptor = fd_; fd_ = -1;
        if (::close(descriptor) != 0) Fail("close cold store");
    }

    void RemoveOwnedFile() {
        if (removed_) return;
        // Verify the path still names the exact regular inode created by this
        // object. A replaced path/symlink must never be removed by cleanup.
        struct stat identity {};
        if (::lstat(path_.c_str(), &identity) != 0) Fail("inspect owned cold-store file before removal");
        if (!S_ISREG(identity.st_mode) || identity.st_dev != device_ || identity.st_ino != inode_)
            throw std::runtime_error("refusing to remove a replaced cold-store path");
        Close();
        if (::unlink(path_.c_str()) != 0) Fail("remove owned cold-store file");
        removed_ = true;
    }

private:
    struct Header {
        uint64_t magic;
        uint32_t key_bytes;
        uint32_t present;
        uint64_t sequence;
        uint64_t reserved;
    };
    static_assert(sizeof(Header) == 32, "cold record header must be 32 bytes");
    struct Route {
        uint64_t hash;
        uint64_t offset;
        uint32_t pages;
        uint32_t reserved;
    };
    static constexpr uint64_t kMagic = 0x4158494f4d434b31ULL;
    std::string path_;
    std::vector<Route> routes_;
    void* buffer_ = nullptr;
    int fd_ = -1;
    unsigned hash_bits_;
    uint64_t end_offset_ = 0;
    dev_t device_ {};
    ino_t inode_ {};
    bool loaded_ = false;
    bool removed_ = false;
    Counters counters_;

    [[noreturn]] static void Fail(const char* action) {
        throw std::system_error(errno, std::generic_category(), action);
    }
    void RequireOpen() const {
        if (fd_ < 0) throw std::logic_error("cold store is closed");
    }
    static void CheckKey(std::string_view key) {
        if (key.size() > kMaxKeyBytes)
            throw std::invalid_argument("cold-store key exceeds the explicit 4096-byte fixture bound");
    }
    uint64_t Hash(std::string_view key) const noexcept {
        const uint64_t hash = XXH64(key.data(), key.size(), 0);
        return hash_bits_ == 64 ? hash : (hash_bits_ ? hash & ((uint64_t{1} << hash_bits_) - 1) : 0);
    }
    static uint32_t Pages(size_t bytes) noexcept {
        return static_cast<uint32_t>((sizeof(Header) + bytes + kValueBytes + kPageBytes - 1) / kPageBytes);
    }
    static bool RouteLess(const Route& a, const Route& b) noexcept {
        return a.hash < b.hash || (a.hash == b.hash && a.offset < b.offset);
    }
    Header HeaderFromBuffer() const {
        Header header;
        std::memcpy(&header, buffer_, sizeof(header));
        return header;
    }
    Header ReadRecord(const Route& route) {
        const size_t bytes = size_t{route.pages} * kPageBytes;
        if (!route.pages || bytes > kBufferBytes)
            throw std::runtime_error("invalid cold-store route extent");
        Read(route.offset, bytes);
        const Header header = HeaderFromBuffer();
        if (header.magic != kMagic || header.key_bytes > kMaxKeyBytes || header.present > 1 ||
            header.reserved || Pages(header.key_bytes) != route.pages)
            throw std::runtime_error("invalid cold-store record header");
        return header;
    }
    std::vector<Route>::iterator Find(std::string_view key) {
        const uint64_t hash = Hash(key);
        auto candidate = std::lower_bound(routes_.begin(), routes_.end(), hash,
            [](const Route& route, uint64_t value) { return route.hash < value; });
        for (; candidate != routes_.end() && candidate->hash == hash; ++candidate) {
            const Header header = ReadRecord(*candidate);
            if (header.key_bytes == key.size() &&
                (key.empty() || std::memcmp(static_cast<const char*>(buffer_) + sizeof(Header), key.data(), key.size()) == 0))
                return candidate;
        }
        return routes_.end();
    }
    void Append(std::string_view key, bool present, uint64_t seq, bool sorted_insert) {
        const uint32_t pages = Pages(key.size());
        const size_t bytes = size_t{pages} * kPageBytes;
        if (end_offset_ > uint64_t(std::numeric_limits<off_t>::max()) - bytes)
            throw std::overflow_error("cold-store file offset overflow");
        if (routes_.size() == routes_.capacity()) {
            if (routes_.size() > routes_.max_size() / 2)
                throw std::overflow_error("cold-store route capacity overflow");
            routes_.reserve(std::max(size_t{8}, routes_.size() * 2));
        }
        std::memset(buffer_, 0, bytes);
        const Header header{kMagic, static_cast<uint32_t>(key.size()), present ? 1u : 0u, seq, 0};
        std::memcpy(buffer_, &header, sizeof(header));
        if (!key.empty()) std::memcpy(static_cast<char*>(buffer_) + sizeof(Header), key.data(), key.size());
        const Route route{Hash(key), end_offset_, pages, 0};
        Write(end_offset_, bytes);
        if (sorted_insert) {
            const auto position = std::lower_bound(routes_.begin(), routes_.end(), route, RouteLess);
            routes_.insert(position, route);
        } else routes_.push_back(route);
        end_offset_ += bytes;
    }
    void Read(uint64_t offset, size_t bytes) {
        ssize_t transferred;
        do {
            ++counters_.read_ops;
            transferred = ::pread(fd_, buffer_, bytes, static_cast<off_t>(offset));
        } while (transferred < 0 && errno == EINTR);
        if (transferred < 0) Fail("O_DIRECT cold-store pread");
        counters_.read_bytes += static_cast<uint64_t>(transferred);
        if (static_cast<size_t>(transferred) != bytes)
            throw std::runtime_error("short O_DIRECT cold-store pread");
    }
    void Write(uint64_t offset, size_t bytes) {
        ssize_t transferred;
        do {
            ++counters_.write_ops;
            transferred = ::pwrite(fd_, buffer_, bytes, static_cast<off_t>(offset));
        } while (transferred < 0 && errno == EINTR);
        if (transferred < 0) Fail("O_DIRECT cold-store pwrite");
        counters_.write_bytes += static_cast<uint64_t>(transferred);
        if (static_cast<size_t>(transferred) != bytes)
            throw std::runtime_error("short O_DIRECT cold-store pwrite");
    }
    void Sync() {
        int status;
        do { ++counters_.sync_ops; status = ::fdatasync(fd_); } while (status < 0 && errno == EINTR);
        if (status < 0) Fail("cold-store fdatasync");
    }
};

} // namespace exactkeys::research
