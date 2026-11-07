#pragma once

#include <cerrno>
#include "storage_io.h"
#include "io_account.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <mutex>
#include <optional>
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
    struct PublishedBatchReadExtent {
        uint64_t first_offset;
        uint64_t first_record;
        size_t records;
        size_t block_count;
        size_t block_records;
        size_t mask_bytes;
        uint64_t read_token;
        const StreamingRouteJournal* owner;
    };
    struct PublishedBatchBlock {
        const uint8_t* records;
        size_t count;
        bool ahead_of_global_minimum;
        uint64_t physical_read_bytes;
    };

    StreamingRouteJournal(std::string path, size_t mask_bytes,
                          CompactionRoutePipeline* pipeline = nullptr,
                          bool ordered_pages = true, size_t producers = 0)
        : path_(std::move(path)), mask_bytes_(mask_bytes), pipeline_(pipeline),
          retry_context_(current_io_retry_context),
          retry_job_(current_io_retry_job),
          max_transfer_bytes_(storage::MaxTransferBytesForPath(path_)),
          ordered_pages_(ordered_pages), producers_(producers) {
        if (mask_bytes == 0 || mask_bytes > kBlockBytes - sizeof(Header) - 8)
            throw std::invalid_argument("invalid streaming provenance width");
        if (producers > (kBlockBytes - sizeof(Header) - 8 - mask_bytes) / 8)
            throw std::invalid_argument("too many streaming producers");
        header_bytes_ = sizeof(Header) + producers * sizeof(uint64_t);
        mapping_ = ::mmap(nullptr, kResidentBytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping_ == MAP_FAILED) throw std::bad_alloc();
        write_ = static_cast<uint8_t*>(mapping_);
        read_ = write_ + kBlockBytes;
        try { for (uint64_t attempt = 0;;) {
            fd_ = axiom::storage::open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_DIRECT |
                                       O_CLOEXEC, 0644);
            if (fd_ >= 0) break;
            const int error = errno;
            if (error == EEXIST || IoErrnoIsBug(error)) {
                throw std::system_error(error, std::system_category(), path_);
            }
            IoRetryBackoff("stream-route-open", error, ++attempt, path_.c_str());
        } } catch (...) { ::munmap(mapping_, kResidentBytes); mapping_ = MAP_FAILED; throw; }
    }

    StreamingRouteJournal(const StreamingRouteJournal&) = delete;
    StreamingRouteJournal& operator=(const StreamingRouteJournal&) = delete;
    ~StreamingRouteJournal() {
        // Every producer and read helper must have joined before destruction.
        if (write_pending_) std::abort();
        IoRetryScope retry_scope(retry_context_, retry_job_);
        if (fd_ >= 0) axiom::storage::close(fd_);
        bool unlinked = false;
        for (uint64_t attempt = 0;;) {
            if (axiom::storage::unlink(path_.c_str()) == 0 || errno == ENOENT) {
                unlinked = true;
                break;
            }
            const int error = errno;
            if (IoErrnoIsBug(error)) std::abort();
            if (retry_context_ != nullptr && retry_context_->closing()) {
                retry_context_->RecordCloseError(error);
                break;
            }
            try {
                IoRetryBackoff("stream-route-unlink", error, ++attempt, path_.c_str());
            } catch (const IoShutdownError&) {
                // Close can start between the check above and the timed wait.
                // Cleanup must retain the sticky error and finish unmapping,
                // not throw through this noexcept destructor.
                break;
            }
        }
        if (pipeline_ != nullptr && unlinked)
            pipeline_->AccountScratchUnlink(physical_written_.load(std::memory_order_relaxed));
        ::munmap(mapping_, kResidentBytes);
    }

    size_t block_records() const {
        return (kBlockBytes - header_bytes_) / (sizeof(uint64_t) + mask_bytes_);
    }
    // pending_records requires appender ownership (or all appenders joined).
    uint64_t pending_records() const {
        return appended_ - consumed_.load(std::memory_order_acquire);
    }
    // Logical sealed prefix: Finish may publish its terminal block from RAM.
    uint64_t written_bytes() const { return written_.load(std::memory_order_acquire); }
    uint64_t physical_written_bytes() const {
        return physical_written_.load(std::memory_order_acquire);
    }
    uint64_t readable_records() const {
        // Observing consumption also observes the publication it consumed.
        const uint64_t consumed = consumed_.load(std::memory_order_acquire);
        return sealed_records_.load(std::memory_order_acquire) - consumed;
    }

    // Return the zero-initialized provenance mask for this record. The caller
    // fills contributor bits before the next Append/Seal/Peek call.
    uint8_t* Append(uint64_t hash, uint64_t end_page, size_t producer = 0) {
        CheckLegacyAppender();
        if (finished_) throw std::logic_error("append after streaming journal finish");
        if (producer >= std::max<size_t>(1, producers_))
            throw std::invalid_argument("invalid streaming producer");
        if (ordered_pages_ && end_page < last_page_)
            throw std::logic_error("stream frontier reversed");
        // The streaming scheduler seals only full blocks and one terminal
        // tail. Legacy clients may seal partial intermediate blocks; they
        // retain ordinary Peek support, but cannot index a batch by count.
        if (partial_sealed_)
            packed_prefix_.store(false, std::memory_order_release);
        if (fill_ == block_records()) Seal();
        uint8_t* record = write_ + header_bytes_ + fill_ * (8u + mask_bytes_);
        std::memcpy(record, &hash, sizeof(hash));
        std::memset(record + 8, 0, mask_bytes_);
        ++fill_;
        ++appended_;
        last_page_ = end_page;
        block_end_page_ = std::max(block_end_page_, end_page);
        if (producers_ != 0) {
            auto* requirement = write_ + sizeof(Header) + producer * 8u;
            uint64_t prior;
            std::memcpy(&prior, requirement, sizeof(prior));
            prior = std::max(prior, end_page);
            std::memcpy(requirement, &prior, sizeof(prior));
        }
        return record + 8;
    }

    // The caller owns the append mutex and supplies a disjoint producer
    // buffer containing [hash, end_page, provenance] records. Hash partitioning
    // can reorder pages, so this bulk API is only for unordered producer-aware
    // journals. Update each block's cumulative producer requirement once,
    // without first clearing provenance that the caller will overwrite.
    void AppendProducerRecords(const uint8_t* records, size_t count,
                               size_t producer) {
        CheckLegacyAppender();
        if (finished_) throw std::logic_error("append after streaming journal finish");
        if (ordered_pages_ || producers_ == 0 || producer >= producers_ ||
            (count != 0 && records == nullptr) ||
            count > SIZE_MAX / (16u + mask_bytes_))
            throw std::invalid_argument("invalid streaming producer batch");
        if (count == 0) return;
        if (partial_sealed_)
            packed_prefix_.store(false, std::memory_order_release);
        if (mask_bytes_ == 1) AppendProducerRecordsImpl<1>(records, count, producer);
        else if (mask_bytes_ == 2) AppendProducerRecordsImpl<2>(records, count, producer);
        else AppendProducerRecordsImpl<0>(records, count, producer);
    }

    // The caller owns append_lock on entry and return. A nonblocking call may
    // consume a prefix when both fixed blocks are occupied; retry only the
    // remainder after visiting other domains. A blocking call releases the
    // mutex while waiting. The sealing producer owns and joins its own I/O.
    // minimum_batch_records is the existing admission minimum, not a new knob.
    // Every consumer must honor that minimum until all appenders join; final
    // smaller batches and Finish cannot run while a producer owns pending I/O.
    size_t AppendProducerRecordsAvailable(const uint8_t* records, size_t count,
        size_t producer, size_t minimum_batch_records,
        std::unique_lock<std::mutex>& append_lock, bool blocking) {
        if (!append_lock.owns_lock())
            throw std::invalid_argument("streaming append requires ownership");
        if (write_error_) std::rethrow_exception(write_error_);
        if (finished_) throw std::logic_error("append after streaming journal finish");
        if (ordered_pages_ || producers_ == 0 || producer >= producers_ ||
            (count != 0 && records == nullptr) ||
            count > SIZE_MAX / (16u + mask_bytes_) ||
            minimum_batch_records == 0 || minimum_batch_records % block_records() != 0)
            throw std::invalid_argument("invalid available streaming batch");
        if (overlap_minimum_ != 0 && overlap_minimum_ != minimum_batch_records)
            throw std::logic_error("streaming admission minimum changed");
        overlap_minimum_ = minimum_batch_records;
        if (partial_sealed_)
            packed_prefix_.store(false, std::memory_order_release);
        size_t done = 0;
        while (done != count) {
            if (write_error_) std::rethrow_exception(write_error_);
            if (fill_ == block_records()) {
                if (write_pending_) {
                    if (!blocking) return done;
                    write_completed_.wait(append_lock, [this] { return !write_pending_; });
                    continue;
                }
                SealAvailable(append_lock);
                continue;
            }
            const size_t take = std::min(count - done, block_records() - fill_);
            const uint8_t* next = records + done * (16u + mask_bytes_);
            // This chunk fits the current block, so the legacy kernel cannot
            // seal or wait. Its copies remain under short append ownership.
            if (mask_bytes_ == 1) AppendProducerRecordsImpl<1>(next, take, producer);
            else if (mask_bytes_ == 2) AppendProducerRecordsImpl<2>(next, take, producer);
            else AppendProducerRecordsImpl<0>(next, take, producer);
            done += take;
        }
        return done;
    }

    // Release a rejected admission or failed read only after all helpers have
    // joined. Successful BatchPublished/Peek retain the lease until Commit,
    // Consume, or this explicit abandonment; their returned pointers stay live.
    void AbandonReadBuffer() noexcept {
        batch_read_records_ = 0;
        read_valid_ = false;
        cached_offset_ = UINT64_MAX;
        cached_bytes_ = 0;
        ReleaseReadBufferLease();
    }

    class ReadBufferGuard {
    public:
        explicit ReadBufferGuard(StreamingRouteJournal& journal,
                                 bool invalidate = true) noexcept
            : journal_(&journal), invalidate_(invalidate) {}
        ~ReadBufferGuard() {
            if (journal_ == nullptr) return;
            if (invalidate_) journal_->AbandonReadBuffer();
            else journal_->ReleaseReadBufferLease();
        }
        ReadBufferGuard(const ReadBufferGuard&) = delete;
        ReadBufferGuard& operator=(const ReadBufferGuard&) = delete;
        void Keep() noexcept { journal_ = nullptr; }
    private:
        StreamingRouteJournal* journal_;
        bool invalidate_;
    };

    void Seal() {
        CheckLegacyAppender();
        if (finished_) throw std::logic_error("seal after streaming journal finish");
        if (fill_ == 0) return;
        const uint64_t offset = written_.load(std::memory_order_relaxed);
        const Header header{kMagic, offset / kBlockBytes, fill_, block_end_page_};
        std::memcpy(write_, &header, sizeof(header));
        // Successful I/O precedes every prefix publication.
        Transfer(write_, offset, true);
        physical_written_.fetch_add(kBlockBytes, std::memory_order_relaxed);
        sealed_records_.fetch_add(fill_, std::memory_order_release);
        if (fill_ != block_records()) partial_sealed_ = true;
        fill_ = 0;
        block_end_page_ = 0;
        // Keep cumulative per-producer requirements for the complete journal
        // prefix. They live in the existing write block. A target batch's
        // last header can now prove readiness of every preceding block; old
        // consumed requirements cannot re-block monotonic producer frontiers.
        if (pipeline_ != nullptr) pipeline_->AccountScratchWrite(kBlockBytes);
        written_.store(offset + kBlockBytes, std::memory_order_release);
    }

    // The caller has joined every appender and retains append ownership. The
    // existing write block is now immutable for the rest of this journal's
    // lifetime, so its final full or partial block needs no disk round trip.
    // Older blocks retain their original physical offsets and FIFO ordering.
    // Recovery never consumes these scratch journals; durable source runs stay
    // authoritative until the ordinary output metadata commit/retirement.
    void Finish() {
        CheckLegacyAppender();
        if (finished_) return;
        if (fill_ != 0) {
            const uint64_t offset = written_.load(std::memory_order_relaxed);
            ValidateTransferOffset(offset, kBlockBytes);
            const Header header{kMagic, offset / kBlockBytes, fill_, block_end_page_};
            std::memcpy(write_, &header, sizeof(header));
            // ReadBlock may concurrently be serving the disk prefix. Publish
            // the immutable tail through an atomic marker, not a plain flag.
            terminal_offset_.store(offset, std::memory_order_release);
            sealed_records_.fetch_add(fill_, std::memory_order_release);
            if (fill_ != block_records()) partial_sealed_ = true;
            fill_ = 0;
            written_.store(offset + kBlockBytes, std::memory_order_release);
        }
        finished_ = true;
    }

    // A whole physical block is withheld if even its last record reaches
    // beyond the published closed-chunk frontier. No partial-record exposure.
    bool Peek(uint64_t published_end_page, const uint8_t** records,
              size_t* count) {
        if (!AcquireReadBufferLease()) return false;
        ReadBufferGuard lease(*this, false);
        if (!ReadNextBlock()) return false;
        if (read_header_.end_page > published_end_page) return false;
        Expose(records, count);
        lease.Keep();
        return true;
    }

    // A mixed block waits for each prefix contributor's own output pages,
    // not for the slowest unrelated partition to reach the largest page in
    // the block. The caller supplies monotonic acquire-loaded frontiers whose
    // publication follows readable output metadata. No coherent global
    // snapshot is needed: each requirement independently proves visibility.
    template <class Frontier>
    bool PeekPublished(size_t producers, Frontier&& frontier,
                       const uint8_t** records, size_t* count,
                       bool* ahead_of_global_minimum = nullptr) {
        if (producers_ == 0 || producers != producers_)
            throw std::invalid_argument("streaming frontier shape mismatch");
        if (!AcquireReadBufferLease()) return false;
        ReadBufferGuard lease(*this, false);
        if (!ReadNextBlock()) return false;
        if (!RequirementsPublished(frontier, ahead_of_global_minimum)) return false;
        Expose(records, count);
        lease.Keep();
        return true;
    }

    // Readiness of an entire coalesced batch, without dispatching a worker or
    // allocating another buffer. All blocks before the terminal tail must be
    // full, and the requested record count must end at a physical block end.
    // The final block's cumulative requirements prove the entire prefix. Its
    // aligned header is cached in the existing read buffer while waiting.
    // This invalidates prior Peek pointers/consumability; a subsequent Peek
    // reloads the actual cursor block before exposing or consuming records.
    template <class Frontier>
    bool BatchPublished(size_t records, size_t producers, Frontier&& frontier) {
        if (records == 0 || producers_ == 0 || producers != producers_)
            throw std::invalid_argument("invalid streaming batch shape");
        if (!AcquireReadBufferLease()) return false;
        ReadBufferGuard lease(*this, false);
        read_valid_ = false;
        const uint64_t written = written_.load(std::memory_order_acquire);
        if (!packed_prefix_.load(std::memory_order_acquire))
            throw std::logic_error("streaming batch requires full nonterminal blocks");
        const uint64_t blocks_before_last = (records - 1u) / block_records();
        if (blocks_before_last > (UINT64_MAX - read_offset_) / kBlockBytes)
            throw std::length_error("streaming batch offset overflow");
        const uint64_t last_offset = read_offset_ + blocks_before_last * kBlockBytes;
        if (last_offset >= written) return false;
        const size_t header_read_bytes = (header_bytes_ + 4095u) & ~size_t{4095};
        ReadBlock(last_offset, header_read_bytes);
        const size_t last_count = records - blocks_before_last * block_records();
        if (read_header_.count != last_count)
            throw std::logic_error("streaming batch splits a physical block");
        if (!RequirementsPublished(frontier, nullptr)) return false;
        lease.Keep();
        return true;
    }

    // One consumer owns the cursor. It may fan this immutable, fully published
    // extent out to read-only helpers, but must join them before another legacy
    // Peek/Consume/Begin operation or Commit. Appenders may continue publishing
    // later blocks. An unsuccessful read leaves the complete cursor untouched.
    template <class Frontier>
    std::optional<PublishedBatchReadExtent> BeginPublishedBatch(
        size_t records, size_t producers, Frontier&& frontier) {
        ReadBufferGuard lease(*this, false);
        if (records == 0 || producers_ == 0 || producers != producers_)
            throw std::invalid_argument("invalid published batch read shape");
        if (records > readable_records() || !BatchPublished(records, producers, frontier))
            return std::nullopt;
        if (batch_read_token_ == UINT64_MAX)
            throw std::overflow_error("published batch read token overflows");
        ++batch_read_token_;
        batch_read_records_ = records;
        PublishedBatchReadExtent extent{
            read_offset_, consumed_.load(std::memory_order_acquire), records,
            (records - 1u) / block_records() + 1u, block_records(), mask_bytes_,
            batch_read_token_, this};
        ValidatePublishedBatchExtent(extent);
        // A helper can reuse read_ as scratch. Drop the cached-header claim
        // before that happens, including on read failure with no final Commit.
        read_valid_ = false;
        cached_offset_ = UINT64_MAX;
        cached_bytes_ = 0;
        lease.Keep();
        return extent;
    }

    // Existing lane-zero storage; additional lanes must supply separately
    // reserved, disjoint 64 KiB page-aligned scratch. No helper touches cached
    // cursor state, and this pointer stays alive until all helpers have joined.
    uint8_t* BatchReadBuffer() noexcept { return read_; }

    template <class Frontier>
    PublishedBatchBlock ReadPublishedBatchBlock(
        const PublishedBatchReadExtent& extent, size_t relative_block,
        uint8_t* aligned_scratch, size_t producers, Frontier&& frontier) const {
        ValidatePublishedBatchExtent(extent);
        if (relative_block >= extent.block_count || aligned_scratch == nullptr ||
            reinterpret_cast<uintptr_t>(aligned_scratch) % 4096u != 0 ||
            producers_ == 0 || producers != producers_)
            throw std::invalid_argument("invalid parallel streaming block read");
        const uint64_t offset = extent.first_offset +
            static_cast<uint64_t>(relative_block) * kBlockBytes;
        const bool in_ram = terminal_offset_.load(std::memory_order_acquire) == offset;
        if (in_ram) {
            std::memcpy(aligned_scratch, write_, kBlockBytes);
        } else {
            Transfer(aligned_scratch, offset, false);
            if (pipeline_ != nullptr) pipeline_->AccountScratchRead(kBlockBytes);
        }
        Header header;
        std::memcpy(&header, aligned_scratch, sizeof(header));
        const size_t expected_count = relative_block + 1u == extent.block_count
            ? extent.records - relative_block * extent.block_records
            : extent.block_records;
        if (header.magic != kMagic || header.ordinal != offset / kBlockBytes ||
            header.count != expected_count)
            throw std::logic_error("invalid published batch block");
        bool early = false;
        if (!RequirementsPublishedFrom(aligned_scratch, header, frontier, &early))
            throw std::logic_error("published batch block lost its frontier");
        return PublishedBatchBlock{
            aligned_scratch + header_bytes_, expected_count, early,
            in_ram ? uint64_t{0} : kBlockBytes};
    }

    // Call only after every helper succeeded and joined. This is the sole
    // consumer mutation for the whole extent; a stale/double commit is invalid.
    void CommitPublishedBatch(const PublishedBatchReadExtent& extent) {
        ValidatePublishedBatchExtent(extent);
        consumed_.fetch_add(extent.records, std::memory_order_release);
        read_offset_ += static_cast<uint64_t>(extent.block_count) * kBlockBytes;
        batch_read_records_ = 0;
        read_valid_ = false;
        cached_offset_ = UINT64_MAX;
        cached_bytes_ = 0;
        ReleaseReadBufferLease();
    }

    void Consume() {
        if (!read_lease_ || !read_valid_ || cached_offset_ != read_offset_ ||
            cached_bytes_ != kBlockBytes)
            throw std::logic_error("unread streaming block consumed");
        consumed_.fetch_add(read_header_.count, std::memory_order_release);
        read_offset_ += kBlockBytes;
        read_valid_ = false;
        ReleaseReadBufferLease();
    }

private:
    void CheckLegacyAppender() const {
        if (write_error_) std::rethrow_exception(write_error_);
        if (write_pending_)
            throw std::logic_error("legacy append while streaming write pending");
    }

    // Low bits are the reader lease or writer loan; upper bits identify the
    // physical read-buffer generation. Only the consumer touches its caches.
    static constexpr uint64_t kReadLease = 1;
    static constexpr uint64_t kWriteLoan = 2;
    static constexpr uint64_t kBufferRoles = 3;
    bool AcquireReadBufferLease() {
        if (read_lease_) return true;
        uint64_t state = read_buffer_state_.load(std::memory_order_acquire);
        for (;;) {
            if ((state & kWriteLoan) != 0) return false;
            if ((state & kReadLease) != 0)
                throw std::logic_error("multiple streaming readers");
            if (read_buffer_state_.compare_exchange_weak(state, state | kReadLease,
                    std::memory_order_acquire, std::memory_order_acquire)) break;
        }
        read_lease_ = true;
        if (read_generation_ != state) {
            read_generation_ = state;
            read_valid_ = false;
            cached_offset_ = UINT64_MAX;
            cached_bytes_ = 0;
        }
        return true;
    }
    void ReleaseReadBufferLease() noexcept {
        if (!read_lease_) return;
        // Another Peek/BatchPublished ends any previously exposed pointer.
        // Keep header bytes cached, but never leave Consume authorized after
        // the physical buffer is available for a writer loan.
        read_valid_ = false;
        read_lease_ = false;
        const uint64_t before = read_buffer_state_.fetch_and(~kReadLease,
            std::memory_order_release);
        if ((before & kBufferRoles) != kReadLease) std::abort();
    }

    // Called under the external append mutex, only for a full block. Holding
    // that mutex is not required by I/O: the block has a distinct immutable
    // owner until this same producer completes or reports its failure.
    void SealAvailable(std::unique_lock<std::mutex>& append_lock) {
        if (write_pending_ || fill_ != block_records()) std::abort();
        const uint64_t offset = written_.load(std::memory_order_relaxed);
        const size_t records = fill_;
        uint8_t* const sealed = write_;
        const Header header{kMagic, offset / kBlockBytes, records, block_end_page_};
        std::memcpy(sealed, &header, sizeof(header));
        uint64_t state = read_buffer_state_.load(std::memory_order_acquire);
        bool loan = false;
        // No nonfinal consumer can become eligible while this write is held:
        // it is the only producer of the next readable prefix, and it returns
        // read storage before publishing that prefix. Final/drain happens
        // only after every synchronous appender has joined.
        if (readable_records() < overlap_minimum_ &&
            (state & kBufferRoles) == 0 && state <= UINT64_MAX - 4u)
            loan = read_buffer_state_.compare_exchange_strong(state, state | kWriteLoan,
                std::memory_order_acq_rel, std::memory_order_acquire);
        if (loan) {
            std::memcpy(read_ + sizeof(Header), sealed + sizeof(Header),
                        producers_ * sizeof(uint64_t));
            write_ = read_;
            fill_ = 0;
            block_end_page_ = 0;
        }
        write_pending_ = true;
        append_lock.unlock();
        try {
            Transfer(sealed, offset, true);
        } catch (...) {
            const auto error = std::current_exception();
            append_lock.lock();
            write_error_ = error;
            if (loan) {
                read_ = sealed;
                read_buffer_state_.store(state + 4u, std::memory_order_release);
            }
            write_pending_ = false;
            write_completed_.notify_all();
            std::rethrow_exception(error);
        }
        append_lock.lock();
        if (loan) {
            read_ = sealed;
            read_buffer_state_.store(state + 4u, std::memory_order_release);
        } else {
            fill_ = 0;
            block_end_page_ = 0;
        }
        physical_written_.fetch_add(kBlockBytes, std::memory_order_relaxed);
        sealed_records_.fetch_add(records, std::memory_order_release);
        if (pipeline_ != nullptr) pipeline_->AccountScratchWrite(kBlockBytes);
        written_.store(offset + kBlockBytes, std::memory_order_release);
        write_pending_ = false;
        write_completed_.notify_all();
    }

    void ValidatePublishedBatchExtent(const PublishedBatchReadExtent& extent) const {
        if (!read_lease_ || extent.owner != this || extent.first_offset != read_offset_ ||
            extent.first_record != consumed_.load(std::memory_order_acquire) ||
            extent.records == 0 || extent.records != batch_read_records_ ||
            extent.read_token != batch_read_token_ ||
            extent.block_records != block_records() ||
            extent.mask_bytes != mask_bytes_ ||
            extent.block_count != (extent.records - 1u) / block_records() + 1u ||
            extent.first_offset % kBlockBytes != 0)
            throw std::logic_error("stale or invalid published batch extent");
        const uint64_t offset_max =
            static_cast<uint64_t>(std::numeric_limits<off_t>::max());
        if (extent.first_offset > offset_max ||
            extent.block_count > (offset_max - extent.first_offset) / kBlockBytes)
            throw std::length_error("published batch read extent overflows");
        const uint64_t end = extent.first_offset +
            static_cast<uint64_t>(extent.block_count) * kBlockBytes;
        if (end > written_.load(std::memory_order_acquire) ||
            extent.records > readable_records())
            throw std::logic_error("published batch exceeds the sealed prefix");
    }

    template <size_t FixedMaskBytes>
    void AppendProducerRecordsImpl(const uint8_t* records, size_t count,
                                   size_t producer) {
        const size_t width = FixedMaskBytes == 0 ? mask_bytes_ : FixedMaskBytes;
        const size_t input_stride = 16u + width;
        const size_t output_stride = 8u + width;
        const size_t capacity = block_records();
        while (count != 0) {
            if (fill_ == capacity) Seal();
            const size_t take = std::min(count, capacity - fill_);
            auto* output = write_ + header_bytes_ + fill_ * output_stride;
            uint64_t maximum_page = 0;
            uint64_t final_page = 0;
            for (size_t i = 0; i < take; ++i) {
                const auto* source = records + i * input_stride;
                std::memcpy(output + i * output_stride, source, 8);
                std::memcpy(&final_page, source + 8, 8);
                std::memcpy(output + i * output_stride + 8, source + 16, width);
                maximum_page = std::max(maximum_page, final_page);
            }
            auto* requirement = write_ + sizeof(Header) + producer * 8u;
            uint64_t prior;
            std::memcpy(&prior, requirement, 8);
            prior = std::max(prior, maximum_page);
            std::memcpy(requirement, &prior, 8);
            fill_ += take;
            appended_ += take;
            last_page_ = final_page;
            block_end_page_ = std::max(block_end_page_, maximum_page);
            records += take * input_stride;
            count -= take;
        }
    }

    template <class Frontier>
    bool RequirementsPublished(Frontier&& frontier,
                               bool* ahead_of_global_minimum) const {
        return RequirementsPublishedFrom(read_, read_header_, frontier,
                                         ahead_of_global_minimum);
    }
    template <class Frontier>
    bool RequirementsPublishedFrom(const uint8_t* block, const Header& header,
                                   Frontier&& frontier,
                                   bool* ahead_of_global_minimum) const {
        uint64_t minimum = UINT64_MAX;
        for (size_t producer = 0; producer < producers_; ++producer) {
            uint64_t required;
            std::memcpy(&required, block + sizeof(Header) + producer * 8u, 8);
            const uint64_t published = frontier(producer);
            if (required > published) return false;
            minimum = std::min(minimum, published);
        }
        if (ahead_of_global_minimum != nullptr)
            *ahead_of_global_minimum = header.end_page > minimum;
        return true;
    }

    bool ReadNextBlock() {
        if (read_offset_ == written_.load(std::memory_order_acquire)) return false;
        ReadBlock(read_offset_, kBlockBytes);
        return true;
    }
    void ReadBlock(uint64_t offset, size_t bytes) {
        if (cached_offset_ == offset && cached_bytes_ >= bytes) return;
        read_valid_ = false;
        cached_offset_ = UINT64_MAX;
        cached_bytes_ = 0;
        if (terminal_offset_.load(std::memory_order_acquire) == offset) {
            std::memcpy(read_, write_, bytes);
        } else {
            Transfer(read_, offset, false, bytes);
            if (pipeline_ != nullptr) pipeline_->AccountScratchRead(bytes);
        }
        std::memcpy(&read_header_, read_, sizeof(read_header_));
        if (read_header_.magic != kMagic ||
            read_header_.ordinal != offset / kBlockBytes ||
            read_header_.count == 0 || read_header_.count > block_records())
            throw std::logic_error("invalid streaming route block");
        cached_offset_ = offset;
        cached_bytes_ = bytes;
    }
    void Expose(const uint8_t** records, size_t* count) {
        *records = read_ + header_bytes_;
        *count = static_cast<size_t>(read_header_.count);
        read_valid_ = true;
    }
    static void ValidateTransferOffset(uint64_t offset, size_t transfer_bytes) {
        if (transfer_bytes == 0 || transfer_bytes > kBlockBytes ||
            transfer_bytes % 4096u != 0)
            throw std::invalid_argument("unaligned streaming transfer size");
        if (offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) -
                         transfer_bytes)
            throw std::length_error("streaming route offset overflow");
    }
    void Transfer(uint8_t* buffer, uint64_t offset, bool writing,
                  size_t transfer_bytes = kBlockBytes) const {
        IoRetryScope retry_scope(retry_context_, retry_job_);
        ValidateTransferOffset(offset, transfer_bytes);
        size_t done = 0;
        for (uint64_t attempt = 0; done != transfer_bytes;) {
            if (retry_context_ != nullptr) retry_context_->ThrowIfCompactionStopped();
            const bool refused = InjectIoFailure(writing ? "stream-route-write" : "stream-route-read");
            // Route scratch is merge I/O: outstanding background pressure.
            IoScope io(writing ? IoAccount::kCompactWrite : IoAccount::kCompactRead,
                       transfer_bytes - done, 1, max_transfer_bytes_);
            const ssize_t bytes = refused ? -1 : writing
                ? axiom::storage::pwrite(fd_, buffer + done, transfer_bytes - done,
                           static_cast<off_t>(offset + done))
                : axiom::storage::pread(fd_, buffer + done, transfer_bytes - done,
                          static_cast<off_t>(offset + done));
            io.Settle(bytes);
            if (bytes > 0) {
                done += static_cast<size_t>(bytes);
                if (done != transfer_bytes && done % 4096 != 0)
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
    IoRetryContext* retry_context_;
    IoRetryJob* retry_job_;
    const size_t max_transfer_bytes_;
    bool ordered_pages_;
    size_t producers_;
    size_t header_bytes_;
    int fd_ = -1;
    void* mapping_ = MAP_FAILED;
    uint8_t* write_ = nullptr;
    uint8_t* read_ = nullptr;
    size_t fill_ = 0;
    uint64_t last_page_ = 0;
    uint64_t block_end_page_ = 0;
    bool partial_sealed_ = false;  // serialized appender only
    bool finished_ = false;        // serialized appender only
    std::atomic<bool> packed_prefix_{true};
    std::atomic<uint64_t> sealed_records_{0};
    uint64_t appended_ = 0;
    std::atomic<uint64_t> consumed_{0};
    std::atomic<uint64_t> written_{0};
    std::atomic<uint64_t> physical_written_{0};
    std::atomic<uint64_t> terminal_offset_{UINT64_MAX};
    uint64_t batch_read_token_ = 0;  // consumer only, immutable while helpers run
    size_t batch_read_records_ = 0;
    uint64_t read_offset_ = 0;
    uint64_t cached_offset_ = UINT64_MAX;
    size_t cached_bytes_ = 0;
    Header read_header_{};
    bool read_valid_ = false;
    // Fixed control state fits the existing per-domain 4 KiB allowance. Data
    // mappings remain exactly kResidentBytes; no completion worker is added.
    std::atomic<uint64_t> read_buffer_state_{0};
    uint64_t read_generation_ = 0; // consumer only
    bool read_lease_ = false;     // consumer only
    bool write_pending_ = false;  // external append mutex
    size_t overlap_minimum_ = 0;  // external append mutex; immutable once set
    std::exception_ptr write_error_; // sticky; external append mutex
    std::condition_variable write_completed_;
};

// All producer records already reside in its fixed buffer. Visit independently
// appendable domains first; only then wait for the remaining domains. Never spin
// on try_lock or queue another buffer. The callback must report success for an
// empty domain and must complete the operation when blocking is true.
template <class Append>
inline void VisitStreamingDomainsReadyFirst(size_t domains, size_t producer,
                                            Append&& append) {
    if (domains == 0 || domains > 256 || (domains & (domains - 1u)) != 0)
        throw std::invalid_argument("invalid streaming domain traversal");
    std::array<uint64_t, 4> pending{};
    // An odd multiplier spreads simultaneous producer starts without changing
    // ordering within any producer/domain stream.
    const size_t start = (producer * 17u) & (domains - 1u);
    for (size_t step = 0; step < domains; ++step) {
        const size_t domain = (start + step) & (domains - 1u);
        if (!append(domain, false)) pending[domain / 64u] |= uint64_t{1} << (domain % 64u);
    }
    for (size_t step = 0; step < domains; ++step) {
        const size_t domain = (start + step) & (domains - 1u);
        if ((pending[domain / 64u] & (uint64_t{1} << (domain % 64u))) != 0 &&
            !append(domain, true))
            throw std::logic_error("blocking streaming append did not finish");
    }
}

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
