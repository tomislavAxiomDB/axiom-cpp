#pragma once

// Private pool-WAL executor. Directory WALs never construct this class.
#include "wal.h"
#include "storage_io.h"
#include "io_account.h"
#include "vma_name.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

namespace axiom {

class WalWritePipeline {
public:
    static constexpr size_t kWorkers = 4;
    static constexpr size_t kSlots = 4; // queued PLUS in-flight, not each
    static constexpr size_t kBlock = 64u << 10;
    static constexpr size_t kPage = 4096;
    static constexpr size_t kPayloadBytes = (kSlots + 1) * kBlock;

    explicit WalWritePipeline(int fd) : fd_(fd) {
        void* allocated = nullptr;
        const int allocation_error = ::posix_memalign(&allocated, kPage, kPayloadBytes);
        if (allocation_error) throw std::system_error(allocation_error, std::system_category(), "WAL pipeline allocation");
        memory_.reset(static_cast<uint8_t*>(allocated));
        for (size_t i = 0; i < kSlots; ++i) slots_[i].data = memory_.get() + i * kBlock;
        stage_ = memory_.get() + kSlots * kBlock;
        struct stat info{};
        if (storage::fstat(fd_, &info) != 0)
            throw std::system_error(errno, std::system_category(), "WAL pipeline stat");
        if (info.st_size < 0) throw std::system_error(EINVAL, std::system_category(), "WAL pipeline size");
        stage_offset_ = info.st_size - info.st_size % kPage;
        staged_ = static_cast<size_t>(info.st_size % kPage);
        published_ = staged_;
        // Reopening preserves exactly the existing byte stream, including any
        // existing footer. Only the last partial page can ever be rewritten.
        size_t read = 0;
        while (read < staged_) {
            const auto got = storage::pread(fd_, stage_ + read, staged_ - read, stage_offset_ + read);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) throw std::system_error(got < 0 ? errno : EIO, std::system_category(), "WAL pipeline prefix");
            read += static_cast<size_t>(got);
        }
        try {
            for (auto& worker : workers_) worker = std::thread([this] { Worker(); });
        } catch (...) {
            Stop(); // join every successfully started thread before freeing data
            throw;
        }
        const auto live = totals_.live_bytes.fetch_add(kPayloadBytes, std::memory_order_relaxed) + kPayloadBytes;
        Maximum(totals_.peak_bytes, live);
        counted_ = true;
    }
    ~WalWritePipeline() {
        Stop(); // descriptor remains alive until every worker has finished
        if (counted_) totals_.live_bytes.fetch_sub(kPayloadBytes, std::memory_order_relaxed);
    }
    WalWritePipeline(const WalWritePipeline&) = delete;
    WalWritePipeline& operator=(const WalWritePipeline&) = delete;

    // All producer/stage methods run under WAL::buffer_.lock. Workers NEVER
    // acquire that lock, and release queue_mutex_ before issuing any data I/O.
    std::error_code Append(const uint8_t* data, size_t bytes) {
        if (auto error = Error()) return error;
        if (bytes > uint64_t(INT64_MAX) - uint64_t(stage_offset_) - staged_)
            return Remember(EOVERFLOW);
        while (bytes) {
            const size_t count = std::min(bytes, kBlock - staged_);
            std::memcpy(stage_ + staged_, data, count);
            staged_ += count; data += count; bytes -= count;
            if (staged_ == kBlock) {
                if (auto error = Submit()) return error;
            }
        }
        return Error();
    }
    std::error_code Drain() {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        available_.wait(lock, [this] { return outstanding_ == 0; });
        return Error();
    }
    std::error_code Flush() {
        if (auto error = Drain()) return error;
        // A publication boundary never leaves holes from out-of-order jobs.
        // Publish only NEW bytes; storage handles the normal partial-page RMW.
        if (staged_ > published_) {
            if (auto error = WriteAll(stage_ + published_, staged_ - published_, stage_offset_ + published_))
                return error;
            published_ = staged_;
        }
        // Discard the already-written whole-page prefix. Keeping an entire
        // partial 64KiB block would rewrite up to 60KiB of completed pages on
        // the next job. Retain only the usual partial 4KiB append page instead.
        const size_t complete = staged_ / kPage * kPage;
        const size_t tail = staged_ - complete;
        if (complete && tail) std::memmove(stage_, stage_ + complete, tail);
        stage_offset_ += complete; staged_ = tail; published_ = tail;
        return Error();
    }
    std::error_code Error() const { return std::error_code(error_.load(std::memory_order_acquire), std::system_category()); }
    std::error_code Remember(int error) {
        int expected = 0;
        if (error_.compare_exchange_strong(expected, error ? error : EIO, std::memory_order_acq_rel))
            totals_.errors.fetch_add(1, std::memory_order_relaxed);
        return Error();
    }
    size_t BufferedBytes() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return outstanding_ * kBlock + staged_ - published_;
    }
    static WAL::WritePipelineTotals Totals() {
        return {totals_.submitted.load(std::memory_order_relaxed),
                totals_.completed.load(std::memory_order_relaxed),
                totals_.peak_active.load(std::memory_order_relaxed),
                totals_.live_bytes.load(std::memory_order_relaxed),
                totals_.peak_bytes.load(std::memory_order_relaxed),
                totals_.errors.load(std::memory_order_relaxed)};
    }

private:
    struct Free { void operator()(uint8_t* data) const { std::free(data); } };
    struct Slot { uint8_t* data = nullptr; off_t offset = 0; bool free = true; };
    struct Counters {
        std::atomic<uint64_t> submitted{0}, completed{0}, active{0}, peak_active{0};
        std::atomic<uint64_t> live_bytes{0}, peak_bytes{0}, errors{0};
    };
    static Counters totals_;
    static void Maximum(std::atomic<uint64_t>& maximum, uint64_t value) {
        auto old = maximum.load(std::memory_order_relaxed);
        while (old < value && !maximum.compare_exchange_weak(old, value, std::memory_order_relaxed)) {}
    }
    std::error_code Submit() {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        available_.wait(lock, [this] { return outstanding_ < kSlots || error_.load(std::memory_order_relaxed); });
        if (auto error = Error()) return error;
        size_t index = 0;
        while (!slots_[index].free) ++index;
        auto& slot = slots_[index];
        slot.free = false; slot.offset = stage_offset_;
        std::swap(slot.data, stage_); // transfer ownership, no second 64KiB copy
        staged_ = 0; published_ = 0; stage_offset_ += kBlock;
        ready_[(head_ + ready_count_) % kSlots] = index;
        ++ready_count_; ++outstanding_;
        totals_.submitted.fetch_add(1, std::memory_order_relaxed);
        lock.unlock(); ready_cv_.notify_one();
        return {};
    }
    std::error_code WriteAll(const uint8_t* data, size_t bytes, off_t offset) {
        size_t done = 0;
        while (done < bytes) {
            ssize_t written;
            int write_errno = 0;
            {
                IoScope io(IoAccount::kWalWrite, bytes - done);
                written = storage::pwrite(fd_, data + done, bytes - done, offset + done);
                if (written < 0) write_errno = errno;
                io.Settle(written);
            }
            if (written < 0 && write_errno == EINTR) continue;
            if (written <= 0) return Remember(written < 0 ? write_errno : EIO);
            done += static_cast<size_t>(written);
        }
        return {};
    }
    void Worker() {
        ::pthread_setname_np(::pthread_self(), "axiom-walwrite");
        NameCurrentThreadStack();
        for (;;) {
            size_t index;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                ready_cv_.wait(lock, [this] { return stopping_ || ready_count_ != 0; });
                if (!ready_count_) return;
                index = ready_[head_]; head_ = (head_ + 1) % kSlots; --ready_count_;
            }
            bool success = false;
            if (!Error()) {
                const auto active = totals_.active.fetch_add(1, std::memory_order_relaxed) + 1;
                Maximum(totals_.peak_active, active);
                try { success = !WriteAll(slots_[index].data, kBlock, slots_[index].offset); }
                catch (const std::system_error& e) { Remember(e.code().value()); }
                catch (const std::bad_alloc&) { Remember(ENOMEM); }
                catch (...) { Remember(EIO); }
                totals_.active.fetch_sub(1, std::memory_order_relaxed);
            }
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                slots_[index].free = true; --outstanding_;
                if (success) totals_.completed.fetch_add(1, std::memory_order_relaxed);
            }
            available_.notify_all();
        }
    }
    void Stop() {
        { std::lock_guard<std::mutex> lock(queue_mutex_); stopping_ = true; }
        ready_cv_.notify_all();
        for (auto& worker : workers_) if (worker.joinable()) worker.join();
    }
    int fd_;
    std::unique_ptr<uint8_t, Free> memory_;
    std::array<Slot, kSlots> slots_{};
    std::array<std::thread, kWorkers> workers_;
    uint8_t* stage_ = nullptr;
    off_t stage_offset_ = 0;
    size_t staged_ = 0, published_ = 0;
    mutable std::mutex queue_mutex_;
    std::condition_variable ready_cv_, available_;
    std::array<size_t, kSlots> ready_{};
    size_t head_ = 0, ready_count_ = 0, outstanding_ = 0;
    bool stopping_ = false, counted_ = false;
    std::atomic<int> error_{0};
};

inline WalWritePipeline::Counters WalWritePipeline::totals_;

} // namespace axiom
