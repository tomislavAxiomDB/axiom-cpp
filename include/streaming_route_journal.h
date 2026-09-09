#pragma once

#include <cerrno>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "compaction_route_pipeline.h"
#include "io_retry.h"

namespace axiom::detail {

// One serialized appender and one independent consumer per hash shard. Their
// buffers are disjoint; completed aligned writes publish the readable prefix.
// Output-page frontiers, not key/hash
// ordering guesses, determine which records a consumer may see. Recovery
// ignores this file and reconstructs from the unchanged durable source runs.
class StreamingRouteJournal {
public:
    static constexpr size_t kBlockBytes = 64u << 10;
    static constexpr size_t kResidentBytes = 2u * kBlockBytes;
    struct Header {
        uint64_t magic;
        uint64_t ordinal;
        uint64_t count;
        uint64_t end_page;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x4158494f4d535452);

    StreamingRouteJournal(std::string path, size_t mask_bytes,
                          CompactionRoutePipeline* pipeline = nullptr,
                          bool ordered_pages = true)
        : path_(std::move(path)), mask_bytes_(mask_bytes), pipeline_(pipeline),
          ordered_pages_(ordered_pages) {
        if (mask_bytes == 0 || mask_bytes > kBlockBytes - sizeof(Header) - 8)
            throw std::invalid_argument("invalid streaming provenance width");
        mapping_ = ::mmap(nullptr, kResidentBytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping_ == MAP_FAILED) throw std::bad_alloc();
        write_ = static_cast<uint8_t*>(mapping_);
        read_ = write_ + kBlockBytes;
        for (uint64_t attempt = 0;;) {
            fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_DIRECT |
                                       O_CLOEXEC, 0644);
            if (fd_ >= 0) break;
            const int error = errno;
            if (error == EEXIST || IoErrnoIsBug(error)) {
                ::munmap(mapping_, kResidentBytes);
                throw std::system_error(error, std::system_category(), path_);
            }
            IoRetryBackoff("stream-route-open", error, ++attempt, path_.c_str());
        }
    }

    StreamingRouteJournal(const StreamingRouteJournal&) = delete;
    StreamingRouteJournal& operator=(const StreamingRouteJournal&) = delete;
    ~StreamingRouteJournal() {
        if (fd_ >= 0) ::close(fd_);
        for (uint64_t attempt = 0;;) {
            if (::unlink(path_.c_str()) == 0 || errno == ENOENT) break;
            const int error = errno;
            if (IoErrnoIsBug(error)) std::abort();
            IoRetryBackoff("stream-route-unlink", error, ++attempt, path_.c_str());
        }
        if (pipeline_ != nullptr) pipeline_->AccountScratchUnlink(written_);
        ::munmap(mapping_, kResidentBytes);
    }

    size_t block_records() const {
        return (kBlockBytes - sizeof(Header)) / (sizeof(uint64_t) + mask_bytes_);
    }
    // pending_records requires appender ownership (or all appenders joined).
    uint64_t pending_records() const {
        return appended_ - consumed_.load(std::memory_order_acquire);
    }
    uint64_t written_bytes() const { return written_.load(std::memory_order_acquire); }
    uint64_t readable_records() const {
        // Observing consumption also observes the publication it consumed.
        const uint64_t consumed = consumed_.load(std::memory_order_acquire);
        return sealed_records_.load(std::memory_order_acquire) - consumed;
    }

    // Return the zero-initialized provenance mask for this record. The caller
    // fills contributor bits before the next Append/Seal/Peek call.
    uint8_t* Append(uint64_t hash, uint64_t end_page) {
        if (ordered_pages_ && end_page < last_page_)
            throw std::logic_error("stream frontier reversed");
        if (fill_ == block_records()) Seal();
        uint8_t* record = write_ + sizeof(Header) + fill_ * (8u + mask_bytes_);
        std::memcpy(record, &hash, sizeof(hash));
        std::memset(record + 8, 0, mask_bytes_);
        ++fill_;
        ++appended_;
        last_page_ = end_page;
        block_end_page_ = std::max(block_end_page_, end_page);
        return record + 8;
    }

    void Seal() {
        if (fill_ == 0) return;
        const uint64_t offset = written_.load(std::memory_order_relaxed);
        const Header header{kMagic, offset / kBlockBytes, fill_, block_end_page_};
        std::memcpy(write_, &header, sizeof(header));
        Transfer(write_, offset, true);
        sealed_records_.fetch_add(fill_, std::memory_order_release);
        fill_ = 0;
        block_end_page_ = 0;
        if (pipeline_ != nullptr) pipeline_->AccountScratchWrite(kBlockBytes);
        written_.store(offset + kBlockBytes, std::memory_order_release);
    }

    // A whole physical block is withheld if even its last record reaches
    // beyond the published closed-chunk frontier. No partial-record exposure.
    bool Peek(uint64_t published_end_page, const uint8_t** records,
              size_t* count) {
        if (read_offset_ == written_.load(std::memory_order_acquire)) return false;
        if (!read_valid_) {
            Transfer(read_, read_offset_, false);
            if (pipeline_ != nullptr) pipeline_->AccountScratchRead(kBlockBytes);
            std::memcpy(&read_header_, read_, sizeof(read_header_));
            if (read_header_.magic != kMagic ||
                read_header_.ordinal != read_offset_ / kBlockBytes ||
                read_header_.count == 0 || read_header_.count > block_records())
                throw std::logic_error("invalid streaming route block");
            read_valid_ = true;
        }
        if (read_header_.end_page > published_end_page) return false;
        *records = read_ + sizeof(Header);
        *count = static_cast<size_t>(read_header_.count);
        return true;
    }

    void Consume() {
        if (!read_valid_) throw std::logic_error("unread streaming block consumed");
        consumed_.fetch_add(read_header_.count, std::memory_order_release);
        read_offset_ += kBlockBytes;
        read_valid_ = false;
    }

private:
    void Transfer(uint8_t* buffer, uint64_t offset, bool writing) {
        if (offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) -
                         kBlockBytes)
            throw std::length_error("streaming route offset overflow");
        size_t done = 0;
        for (uint64_t attempt = 0; done != kBlockBytes;) {
            const ssize_t bytes = writing
                ? ::pwrite(fd_, buffer + done, kBlockBytes - done,
                           static_cast<off_t>(offset + done))
                : ::pread(fd_, buffer + done, kBlockBytes - done,
                          static_cast<off_t>(offset + done));
            if (bytes > 0) {
                done += static_cast<size_t>(bytes);
                if (done != kBlockBytes && done % 4096 != 0)
                    throw std::logic_error("unaligned partial streaming I/O");
                continue;
            }
            if (bytes == 0 && !writing)
                throw std::logic_error("short streaming route journal");
            const int error = bytes < 0 ? errno : EIO;
            if (error == EINTR) continue;
            if (IoErrnoIsBug(error))
                throw std::system_error(error, std::system_category(), path_);
            IoRetryBackoff(writing ? "stream-route-write" : "stream-route-read",
                           error, ++attempt, path_.c_str());
        }
    }

    std::string path_;
    size_t mask_bytes_;
    CompactionRoutePipeline* pipeline_;
    bool ordered_pages_;
    int fd_ = -1;
    void* mapping_ = MAP_FAILED;
    uint8_t* write_ = nullptr;
    uint8_t* read_ = nullptr;
    size_t fill_ = 0;
    uint64_t last_page_ = 0;
    uint64_t block_end_page_ = 0;
    std::atomic<uint64_t> sealed_records_{0};
    uint64_t appended_ = 0;
    std::atomic<uint64_t> consumed_{0};
    std::atomic<uint64_t> written_{0};
    uint64_t read_offset_ = 0;
    Header read_header_{};
    bool read_valid_ = false;
};

// Each merge worker batches lock acquisition while feeding the shared hash
// journals. This is fixed RAM only, not a second disk serialization pass.
class StreamingRouteProducerBuffer {
public:
    static constexpr size_t kResidentBytes = 64u << 10;
    StreamingRouteProducerBuffer(size_t mask_bytes,
        std::function<void(uint8_t*, size_t)> flush)
        : mask_bytes_(mask_bytes), flush_(std::move(flush)) {
        if (mask_bytes == 0 || mask_bytes > kResidentBytes - 16u)
            throw std::invalid_argument("invalid producer provenance width");
        buffer_ = ::mmap(nullptr, kResidentBytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (buffer_ == MAP_FAILED) throw std::bad_alloc();
    }
    ~StreamingRouteProducerBuffer() { ::munmap(buffer_, kResidentBytes); }
    StreamingRouteProducerBuffer(const StreamingRouteProducerBuffer&) = delete;
    StreamingRouteProducerBuffer& operator=(const StreamingRouteProducerBuffer&) = delete;
    uint8_t* Append(uint64_t hash, uint64_t relative_end_page) {
        const size_t stride = 16u + mask_bytes_;
        if (count_ == kResidentBytes / stride) Flush();
        auto* record = static_cast<uint8_t*>(buffer_) + count_++ * stride;
        std::memcpy(record, &hash, 8);
        std::memcpy(record + 8, &relative_end_page, 8);
        std::memset(record + 16, 0, mask_bytes_);
        return record + 16;
    }
    void Flush() {
        if (count_ == 0) return;
        flush_(static_cast<uint8_t*>(buffer_), count_);
        count_ = 0;
    }
    size_t pending_records() const { return count_; }
private:
    void* buffer_ = MAP_FAILED;
    size_t mask_bytes_;
    size_t count_ = 0;
    std::function<void(uint8_t*, size_t)> flush_;
};

// Group a fixed producer block by high-hash shard in place. Three 16-bit
// tables fit within its existing 4 KiB control allowance. Every permutation
// carries the output page and complete provenance; no second record copy.
inline std::array<uint16_t, 257> PartitionStreamingProducerRecords(
    uint8_t* records, size_t count, size_t mask_bytes, unsigned domain_bits) {
    const size_t stride = 16u + mask_bytes;
    if (domain_bits > 8 || mask_bytes == 0 || mask_bytes > 65520u ||
        count > StreamingRouteProducerBuffer::kResidentBytes / stride)
        throw std::invalid_argument("invalid streaming producer partition");
    std::array<uint16_t, 256> counts{};
    std::array<uint16_t, 256> cursors{};
    std::array<uint16_t, 257> boundaries{};
    const size_t domains = size_t{1} << domain_bits;
    auto domain_of = [&](size_t i) {
        uint64_t hash;
        std::memcpy(&hash, records + i * stride, 8);
        return domain_bits == 0 ? size_t{0}
            : static_cast<size_t>(hash >> (64u - domain_bits));
    };
    for (size_t i = 0; i < count; ++i) ++counts[domain_of(i)];
    for (size_t d = 0; d < domains; ++d) {
        boundaries[d + 1] = static_cast<uint16_t>(boundaries[d] + counts[d]);
        cursors[d] = boundaries[d];
    }
    for (size_t d = 0; d < domains; ++d) {
        while (cursors[d] < boundaries[d + 1]) {
            const size_t at = cursors[d];
            const size_t target = domain_of(at);
            if (target == d) { ++cursors[d]; continue; }
            const size_t to = cursors[target]++;
            if (to >= boundaries[target + 1]) std::abort();
            for (size_t b = 0; b < stride; ++b)
                std::swap(records[at * stride + b], records[to * stride + b]);
        }
    }
    return boundaries;
}

}  // namespace axiom::detail
