#pragma once

#include "axiom/status.h"
#include "storage_io.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <system_error>
#include <utility>
#include <vector>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom::detail {

// Temporary full-hash grouping for an immutable external run. The caller lends
// its existing batch capacity; neither input size nor skew enlarges that loan.
// One partitioning pass runs before generation reservation. Oversized children
// are subdivided depth-first, dropping parent buffers before visiting children.
// Files are database scratch, never publication or recovery authority.
class ExternalHashPartitions {
    struct Header {
        uint64_t magic, file, block, records, checksum;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x4158494f4d485348);

    [[noreturn]] static void Io(const char* operation) {
        throw std::system_error(errno ? errno : EIO, std::system_category(), operation);
    }
    struct Buffer {
        void* data = MAP_FAILED;
        size_t bytes;
        explicit Buffer(size_t size) : bytes(size) {
            data = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (data == MAP_FAILED) throw std::bad_alloc();
        }
        ~Buffer() { if (data != MAP_FAILED) ::munmap(data, bytes); }
        Buffer(const Buffer&) = delete;
        Buffer& operator=(const Buffer&) = delete;
        uint8_t* at(size_t offset = 0) { return static_cast<uint8_t*>(data) + offset; }
    };
    struct File {
        std::string path;
        uint64_t identity, prefix, records = 0, blocks = 0;
        unsigned bits;
        int fd = -1;
        bool owned = false;
        File(std::string name, uint64_t id, uint64_t high, unsigned width)
            : path(std::move(name)), identity(id), prefix(high), bits(width) {}
        ~File() {
            if (fd >= 0) storage::close(fd);
            if (owned) storage::unlink(path.c_str());
        }
        void Finish() {
            if (fd < 0) return;
            const int old = std::exchange(fd, -1);
            if (storage::close(old) != 0) Io("close import hash partition");
        }
    };
    using Files = std::vector<std::unique_ptr<File>>;

public:
    ExternalHashPartitions(std::string directory, size_t batch_records, size_t block_bytes)
        : directory_(std::move(directory)), capacity_(batch_records), block_bytes_(block_bytes) {
        if (capacity_ == 0 || capacity_ > SIZE_MAX / sizeof(uint64_t) ||
            block_bytes_ < 4096 || block_bytes_ % 4096 != 0 ||
            block_bytes_ <= sizeof(Header) ||
            capacity_ * sizeof(uint64_t) / block_bytes_ < 3)
            throw std::invalid_argument("invalid import hash workspace");
        block_records_ = (block_bytes_ - sizeof(Header)) / sizeof(uint64_t);
        // Reserve one input block inside the same loan. Round down, never up.
        const size_t available = capacity_ * sizeof(uint64_t) / block_bytes_ - 1;
        while (fanout_bits_ + 1 < sizeof(size_t) * 8 &&
               (size_t{1} << (fanout_bits_ + 1)) <= available) ++fanout_bits_;
    }
    ExternalHashPartitions(const ExternalHashPartitions&) = delete;
    ExternalHashPartitions& operator=(const ExternalHashPartitions&) = delete;

    // source(emit) streams hashes in their original order and returns Status.
    // It owns only its existing witness decoder; emit retains no input pointer.
    template<class Source>
    Status Prepare(uint64_t records, Source&& source) {
        if (prepared_ || consumed_ || records == 0)
            throw std::logic_error("invalid import hash preparation state");
        expected_ = records;
        const auto status = Partition(records, 0, 0, std::forward<Source>(source), roots_);
        prepared_ = status.ok();
        return status;
    }

    template<class Consumer>
    void Consume(Consumer&& consumer) {
        if (!prepared_ || consumed_) throw std::logic_error("import hashes are not prepared");
        consumed_ = true;
        for (auto& file : roots_) Visit(file, consumer);
        if (delivered_ != expected_) throw std::runtime_error("import hash count changed");
        roots_.clear();
    }

    uint64_t delivered_records() const noexcept { return delivered_; }
    uint64_t batches() const noexcept { return batches_; }
    size_t capacity() const noexcept { return capacity_; }

private:
    unsigned SplitBits(uint64_t records, unsigned used) const {
        uint64_t groups = (records - 1) / capacity_ + 1;
        unsigned wanted = 0;
        for (--groups; groups != 0; groups >>= 1) ++wanted;
        return std::min({std::max(1u, wanted), fanout_bits_, 64u - used});
    }

    void WriteBlock(File& file, uint8_t* bytes, size_t count) {
        if (count == 0 || count > block_records_)
            throw std::logic_error("invalid import hash block");
        if (file.fd < 0) {
            file.fd = storage::open(file.path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_DIRECT | O_CLOEXEC, 0644);
            if (file.fd < 0) Io("create import hash partition");
            file.owned = true;
        }
        const size_t payload = count * sizeof(uint64_t);
        const Header header{kMagic, file.identity, file.blocks, count,
                            XXH3_64bits(bytes + sizeof(Header), payload)};
        std::memcpy(bytes, &header, sizeof(header));
        std::memset(bytes + sizeof(Header) + payload, 0,
                    block_bytes_ - sizeof(Header) - payload);
        for (size_t done = 0; done != block_bytes_;) {
            const ssize_t n = storage::write(file.fd, bytes + done, block_bytes_ - done);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) Io("write import hash partition");
            if (n == 0) { errno = EIO; Io("short import hash write"); }
            done += static_cast<size_t>(n);
        }
        ++file.blocks;
    }

    template<class Source>
    Status Partition(uint64_t records, uint64_t prefix, unsigned used,
                     Source&& source, Files& output) {
        const unsigned bits = SplitBits(records, used);
        if (bits == 0) throw std::logic_error("cannot subdivide complete hash");
        const size_t groups = size_t{1} << bits;
        Buffer buffers(groups * block_bytes_);
        std::vector<size_t> fill(groups, 0);
        Files files(groups);
        uint64_t seen = 0;
        const auto emit = [&](uint64_t hash) {
            if (seen == records || (used && (hash >> (64 - used)) != prefix))
                throw std::runtime_error("import hash partition source changed");
            ++seen;
            const size_t group = (hash >> (64 - used - bits)) & (groups - 1);
            if (!files[group]) {
                if (next_file_ == UINT64_MAX) throw std::overflow_error("import scratch identity exhausted");
                const uint64_t id = next_file_++;
                files[group] = std::make_unique<File>(directory_ + "/.route-" + std::to_string(id),
                    id, (prefix << bits) | group, used + bits);
            }
            auto* bytes = buffers.at(group * block_bytes_);
            std::memcpy(bytes + sizeof(Header) + fill[group] * sizeof(uint64_t), &hash, sizeof(hash));
            ++files[group]->records;
            if (++fill[group] == block_records_) {
                WriteBlock(*files[group], bytes, fill[group]);
                fill[group] = 0;
            }
        };
        const auto status = source(emit);
        if (!status.ok()) return status;
        if (seen != records) throw std::runtime_error("short import hash source");
        for (size_t group = 0; group != groups; ++group) {
            if (!files[group]) continue;
            if (fill[group]) WriteBlock(*files[group], buffers.at(group * block_bytes_), fill[group]);
            files[group]->Finish();
        }
        output = std::move(files);
        return {};
    }

    template<class Emit>
    void Read(const File& file, Emit&& emit) {
        struct Reader {
            int fd;
            ~Reader() { if (fd >= 0) storage::close(fd); }
        } reader{storage::open(file.path.c_str(), O_RDONLY | O_DIRECT | O_CLOEXEC)};
        if (reader.fd < 0) Io("open import hash partition");
        struct stat info{};
        if (storage::fstat(reader.fd, &info) != 0) Io("stat import hash partition");
        if (file.blocks > uint64_t(std::numeric_limits<off_t>::max()) / block_bytes_ ||
            info.st_size != static_cast<off_t>(file.blocks * block_bytes_))
            throw std::runtime_error("import hash partition size changed");
        Buffer buffer(block_bytes_);
        uint64_t seen = 0;
        for (uint64_t block = 0; block != file.blocks; ++block) {
            for (size_t done = 0; done != block_bytes_;) {
                const ssize_t n = storage::read(reader.fd, buffer.at(done), block_bytes_ - done);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) Io("read import hash partition");
                if (n == 0) throw std::runtime_error("truncated import hash partition");
                done += static_cast<size_t>(n);
            }
            Header header{};
            std::memcpy(&header, buffer.data, sizeof(header));
            if (header.magic != kMagic || header.file != file.identity || header.block != block ||
                header.records == 0 || header.records > block_records_ ||
                header.records > file.records - seen ||
                header.checksum != XXH3_64bits(buffer.at(sizeof(Header)), header.records * sizeof(uint64_t)))
                throw std::runtime_error("corrupt import hash partition");
            for (size_t i = 0; i != header.records; ++i) {
                uint64_t hash;
                std::memcpy(&hash, buffer.at(sizeof(Header) + i * sizeof(hash)), sizeof(hash));
                if ((hash >> (64 - file.bits)) != file.prefix)
                    throw std::runtime_error("import hash escaped its partition");
                emit(hash);
            }
            seen += header.records;
        }
        if (seen != file.records) throw std::runtime_error("import hash partition count changed");
    }

    template<class Consumer>
    void Visit(std::unique_ptr<File>& file, Consumer& consumer) {
        if (!file) return;
        if (file->records <= capacity_ || file->bits == 64) {
            std::vector<uint64_t> hashes(static_cast<size_t>(std::min<uint64_t>(file->records, capacity_)));
            size_t count = 0;
            const auto put = [&] {
                if (!count) return;
                consumer(hashes.data(), count);
                delivered_ += count; ++batches_; count = 0;
            };
            Read(*file, [&](uint64_t hash) {
                hashes[count++] = hash;
                if (count == hashes.size()) put();
            });
            put(); file.reset();
            return;
        }
        Files children;
        const auto status = Partition(file->records, file->prefix, file->bits,
            [&](const auto& emit) { Read(*file, emit); return Status{}; }, children);
        if (!status.ok()) throw std::runtime_error(status.ToString());
        file.reset();
        // Partition's buffers have died; only bounded file descriptors/counts
        // survive this recursive call. No ancestor retains a hash array.
        for (auto& child : children) Visit(child, consumer);
    }

    std::string directory_;
    size_t capacity_, block_bytes_, block_records_ = 0;
    unsigned fanout_bits_ = 0;
    uint64_t next_file_ = 0, expected_ = 0, delivered_ = 0, batches_ = 0;
    bool prepared_ = false, consumed_ = false;
    Files roots_;
};

} // namespace axiom::detail
