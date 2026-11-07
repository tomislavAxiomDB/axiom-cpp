#pragma once

#include <cstdint>
#include "storage_io.h"
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <vector>
#include <deque>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include "io_account.h"
#include "optional_compaction_io.h"
#include "io_retry.h"
#include "vma_name.h"

namespace axiom {

// ─── AsyncPageWriter: decouple SSTable page writes from the CPU producing them ─
//
// WHY. A flush thread alternated heavy CPU (record serialization, prefix
// compression, TRLMap inserts — PutHashBatchSection alone is ~23% of load
// cycles and runs HERE) with a BLOCKING O_DIRECT write(). So each thread was
// either computing or waiting on the device, never both, and the device saw a
// low average queue depth. Measured against a ceiling taken at this exact shape
// (20 x 64KB O_DIRECT writers to separate files + 4 x 1MB sequential readers =
// 366 MB/s write + 400 MB/s read = 766 MB/s total):
//     load phase : 289 write + 40 read = 329 MB/s  (43% of the device)
//     churn phase: 198 write + 114 read = 312 MB/s (41%)
// with CPU simultaneously at only ~68% (5.4 of 8 cores). NEITHER resource
// saturated — the classic signature of being latency-bound on serialized
// compute-then-write rather than bandwidth-bound.
//
// HOW (sequential mode). One writer thread per flush drains a FIFO of filled
// buffers while the flush thread fills the next from a small pool. Ordering is
// preserved because there is a single consumer taking work FIFO — load-bearing,
// since write() advances a shared file offset and the SSTable's page order
// defines its fence pointers.
//
// HOW (positional mode, SST lanes). Measured 2026-09-15 on the 5B raw-NVMe
// load: with one blocking write per lane the device saw an average queue depth
// of 1.8 in every no-merge window, 35 us per 32 KiB write, 42% idle, and each
// lane's producer spent 52% of the job blocked in Acquire. Bandwidth needs
// depth. SST callers already know every buffer's page offset, so SubmitAt hands
// disjoint positional writes to one process-wide worker pool (threads created
// once, never per job) and keeps up to depth_limit writes outstanding per lane.
// depth_limit is not a tuning constant: each writer hill-climbs it on its own
// completed bytes per second (up while another outstanding write still raises
// throughput, down when it stops), bounded above only by the buffers it owns.
// Successive writers start from the depth the previous one converged to.
// Completion order does not determine physical page order; Drain() still
// waits for every outstanding write, so durability/publication ordering is
// exactly as before.
//
// DURABILITY. Drain() must be called before any fsync, before closing an fd at
// an SSTable rollover, and before the final metadata is published: it blocks
// until every queued write has completed and returns the first errno seen, so
// no page can still be in flight when the run is declared durable.
// Process-wide positional write workers for SST lanes. Requests are page-
// aligned disjoint pwrites on pool or native fds; the storage layer admits
// aligned positional writes concurrently under a shared lock. Workers apply
// the same environmental-retry / bug-abort taxonomy as the sequential path.
class PageWritePool {
public:
    struct Request {
        int fd = -1;
        uint8_t* buf = nullptr;
        size_t n = 0;
        off_t off = 0;
        IoAccount::Class io_class = IoAccount::kFlushWrite;
        void (*done)(void* ctx, const Request& req, int err) = nullptr;
        void* ctx = nullptr;
        uint64_t submit_ns = 0;
        IoRetryContext* retry_context = nullptr;
        IoRetryJob* retry_job = nullptr;
        size_t max_transfer_bytes = 0;
    };
    static PageWritePool& Instance() {
        static PageWritePool pool;
        return pool;
    }
    size_t thread_count() const { return threads_.size(); }
    void Enqueue(const Request& r) {
        {
            std::lock_guard<std::mutex> l(m_);
            queue_.push_back(r);
        }
        cv_.notify_one();
    }
    static uint64_t NowNs() {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
private:
    PageWritePool() {
        // Workers only block in the device write; the count bounds the device
        // queue depth the flush side can present in total. Same-binary A/B:
        // AXIOM_PAGE_WRITE_THREADS.
        size_t n = 48;
        if (const char* e = std::getenv("AXIOM_PAGE_WRITE_THREADS")) {
            const long v = std::strtol(e, nullptr, 10);
            if (v >= 1 && v <= 256) n = static_cast<size_t>(v);
        }
        threads_.reserve(n);
        try {
            for (size_t i = 0; i < n; ++i) threads_.emplace_back([this] { Run(); });
        } catch (...) {
            // A failed function-local singleton construction runs no pool
            // destructor. No caller can enqueue until construction succeeds,
            // but every successfully started idle worker still borrows this.
            {
                std::lock_guard<std::mutex> lock(m_);
                stop_ = true;
            }
            cv_.notify_all();
            for (auto& worker : threads_)
                if (worker.joinable()) worker.join();
            throw;
        }
    }
    ~PageWritePool() {
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) if (t.joinable()) t.join();
    }
    void Run() {
        (void)pthread_setname_np(pthread_self(), "axiom-pgwr");
        NameCurrentThreadStack();
        for (;;) {
            Request r;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [this] { return !queue_.empty() || stop_; });
                if (queue_.empty()) return;
                r = queue_.front();
                queue_.pop_front();
            }
            // The writer drains this request and its completion before its
            // coordinator can retire the borrowed job. Pool workers never
            // retain the owner between independent requests.
            IoRetryScope retry_scope(r.retry_context, r.retry_job);
            const int err = Perform(r);
            r.done(r.ctx, r, err);
        }
    }
    static int Perform(const Request& r) {
        size_t off = 0;
        IoScope io(r.io_class, r.n, 1, r.max_transfer_bytes);
        // Environmental refusals block and retry with the buffer in hand: this
        // is the only copy of these bytes. Bug-class errnos abort here.
        uint64_t attempt = 0;
        int error = 0;
        try {
          while (off < r.n) {
            if (r.retry_context != nullptr) r.retry_context->ThrowIfFailed();
            if (InjectIoFailure("async-pwrite")) {
                IoRetryBackoff("async-pwrite", errno ? errno : EIO, ++attempt);
                continue;
            }
            const ssize_t w = axiom::storage::pwrite(
                r.fd, r.buf + off, r.n - off, r.off + static_cast<off_t>(off));
            if (w < 0) {
                const int err = errno ? errno : EIO;
                if (IoErrnoIsBug(err)) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "io", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[async-pwrite] FATAL bug-class errno=%d at off=%zu/%zu\n",
                                     err, off, r.n);
                    });
                    std::abort();
                }
                IoRetryBackoff("async-pwrite", err, ++attempt);
                continue;
            }
            if (w == 0) {
                IoRetryBackoff("async-pwrite", EIO, ++attempt);
                continue;
            }
            attempt = 0;
            off += static_cast<size_t>(w);
          }
        } catch (const IoShutdownError& failure) {
            error = failure.code().value();
        }
        io.Settle(static_cast<ssize_t>(off));
        return error;
    }
    std::vector<std::thread> threads_;
    std::deque<Request> queue_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
};

class AsyncPageWriter {
public:
    enum class RecyclePolicy {
        kDiscardAfterWrite,
        kReuseUntilDrain,
    };
    enum class WriteMode {
        kSequential,       // Submit(): one FIFO consumer, write() advances the fd
        kDisjointOffsets,  // SubmitAt(): positional, pooled, adaptive depth
    };

    // io_class attributes this instance's device writes: compaction output and
    // flush output share this class but are different workloads with different
    // latency consequences, and lumping them made the operating point unreadable.
    AsyncPageWriter(size_t buf_size, int nbuf,
                    IoAccount::Class io_class = IoAccount::kFlushWrite,
                    RecyclePolicy recycle = RecyclePolicy::kDiscardAfterWrite,
                    WriteMode mode = WriteMode::kSequential,
                    OptionalCompactionIo* optional_io = nullptr,
                    IoRetryContext* retry_context = current_io_retry_context,
                    IoRetryJob* retry_job = current_io_retry_job,
                    size_t max_transfer_bytes = 0)
        : buf_size_(buf_size), io_class_(io_class), recycle_(recycle), mode_(mode),
          retry_context_(retry_context),
          retry_job_(retry_job && retry_job->context() == retry_context ? retry_job : nullptr),
          max_transfer_bytes_(max_transfer_bytes),
          optional_io_(optional_io), optional_capacity_(optional_io,
              WriterCapacity(buf_size, nbuf)) {
        if (nbuf <= 0 || buf_size == 0 || buf_size % 4096)
            throw std::invalid_argument("page writer requires page-multiple nonempty buffers");
        try {
        for (int i = 0; i < nbuf; ++i) {
            void* p = MAP_FAILED;
            // ENOMEM is environmental: block and retry (memory frees as
            // in-flight merges and flushes complete). alloc_failed_ is
            // retained for call-site compatibility but can no longer be set.
            for (uint64_t attempt = 0;;) {
                p = ::mmap(nullptr, buf_size_, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (p != MAP_FAILED) break;
                IoRetryBackoff("pagewriter-mmap", errno ? errno : ENOMEM,
                               ++attempt);
            }
            NameAnonymousVma(
                p, buf_size_,
                io_class_ == IoAccount::kCompactWrite
                    ? "axiom-compaction-write-buffer"
                    : "axiom-flush-write-buffer");
            // Fresh anonymous mappings already read as zero. Eagerly touching
            // every page made the complete maximum queue depth resident even
            // for a short fold which used only one or two buffers.
            try {
                owned_.push_back(static_cast<uint8_t*>(p));
            } catch (...) {
                // The mapping exists but has not entered owned_ yet. The
                // outer cleanup releases only successfully recorded mappings.
                (void)::munmap(p, buf_size_);
                throw;
            }
            free_.push_back(static_cast<uint8_t*>(p));
        }
        if (mode_ == WriteMode::kSequential) {
            thread_ = std::thread([this] { Run(); });
        } else {
            // One buffer stays with the producer; the rest may be outstanding.
            depth_cap_ = static_cast<size_t>(std::max(1, nbuf - 1));
            depth_limit_ = std::clamp<size_t>(
                g_learned_depth.load(std::memory_order_relaxed), 1, depth_cap_);
            max_depth_seen_ = depth_limit_;
            (void)PageWritePool::Instance();
        }
        } catch (...) {
            for (uint8_t* p : owned_) (void)::munmap(p, buf_size_);
            throw;
        }
    }
    ~AsyncPageWriter() {
        if (mode_ == WriteMode::kSequential) {
            {
                std::lock_guard<std::mutex> l(m_);
                stop_ = true;
            }
            cv_work_.notify_all();
            if (thread_.joinable()) thread_.join();
        } else {
            // Completions touch this object only under m_ and notify under
            // m_, so once inflight_ reads zero here no worker can still be
            // inside a callback for this writer.
            std::unique_lock<std::mutex> l(m_);
            cv_done_.wait(l, [this] { return inflight_ == 0; });
        }
        for (uint8_t* p : owned_) (void)::munmap(p, buf_size_);
    }
    AsyncPageWriter(const AsyncPageWriter&) = delete;
    AsyncPageWriter& operator=(const AsyncPageWriter&) = delete;

    bool alloc_failed() const { return alloc_failed_; }
    WriteMode mode() const { return mode_; }
    // Positional-mode observability: the current outstanding-write limit and
    // the largest it reached while this writer lived.
    size_t depth_limit() const {
        std::lock_guard<std::mutex> l(m_);
        return depth_limit_;
    }
    size_t max_depth_seen() const {
        std::lock_guard<std::mutex> l(m_);
        return max_depth_seen_;
    }
    size_t depth_cap() const { return depth_cap_; }

    // A zeroed, 4096-aligned buffer to fill. Blocks only when every buffer is
    // still in flight — i.e. only when the device is genuinely behind.
    uint8_t* Acquire() {
        if (retry_context_ != nullptr && io_class_ == IoAccount::kCompactWrite)
            retry_context_->ThrowIfCompactionStopped();
        std::unique_lock<std::mutex> l(m_);
        cv_free_.wait(l, [this] { return !free_.empty(); });
        if (retry_context_ != nullptr) retry_context_->ThrowIfFailed();
        if (retry_context_ != nullptr && io_class_ == IoAccount::kCompactWrite)
            retry_context_->ThrowIfCompactionStopped();
        uint8_t* p = free_.back();
        free_.pop_back();
        return p;
    }
    // Hand a filled buffer over. nbytes must be a multiple of 4096 (O_DIRECT).
    // With kReuseUntilDrain, the producer may modify only [buf, buf+nbytes).
    // Fresh mappings are zero; restoring that prefix after each completed
    // write therefore keeps the WHOLE buffer zero without touching its unused
    // suffix. This includes continuation-page headers and final-page padding.
    void Submit(int fd, uint8_t* buf, size_t nbytes) {
        if (retry_context_ != nullptr) retry_context_->ThrowIfFailed();
        if (mode_ != WriteMode::kSequential)
            throw std::logic_error("positional page writer requires SubmitAt");
        auto permit = optional_io_ ? optional_io_->Acquire(nbytes, ScanCompactionPressure::kWrite)
                                  : OptionalCompactionIo::Permit{};
        {
            std::lock_guard<std::mutex> l(m_);
            queue_.push_back(Item{fd, buf, nbytes, 0});
            ++inflight_;
            permit.Disarm();
        }
        cv_work_.notify_one();
    }
    // Disjoint, page-aligned SST regions only: no O_APPEND descriptor, no
    // overlapping concurrent writes, no reliance on the fd's seek position.
    // The fd must outlive Drain/destruction. A later offset may complete
    // first; neither publication nor durability may precede Drain.
    void SubmitAt(int fd, uint8_t* buf, size_t nbytes, off_t offset) {
        if (retry_context_ != nullptr) retry_context_->ThrowIfFailed();
        if (mode_ != WriteMode::kDisjointOffsets)
            throw std::logic_error("explicit offsets require positional writer mode");
        if (offset < 0 || offset % 4096 || nbytes == 0 || nbytes % 4096 ||
            nbytes > buf_size_ || reinterpret_cast<uintptr_t>(buf) % 4096 ||
            static_cast<uint64_t>(nbytes) >
                static_cast<uint64_t>(std::numeric_limits<off_t>::max() - offset))
            throw std::invalid_argument("unaligned or overflowing positional page write");
        auto permit = optional_io_ ? optional_io_->Acquire(nbytes, ScanCompactionPressure::kWrite)
                                  : OptionalCompactionIo::Permit{};
        std::lock_guard<std::mutex> l(m_);
        queue_.push_back(Item{fd, buf, nbytes, offset});
        ++inflight_;
        permit.Disarm();
        PumpLocked();
    }
    // Block until ALL queued/executing writes finished; returns first errno, 0 if clean.
    int Drain() {
        std::unique_lock<std::mutex> l(m_);
        cv_done_.wait(l, [this] { return inflight_ == 0; });
        if (recycle_ == RecyclePolicy::kReuseUntilDrain) {
            // At an SST seal, retire all currently idle pages. An already
            // acquired buffer may contain the next SST's continuation; it is
            // absent from free_ and MUST survive this boundary. The mutex
            // prevents an Acquire from racing with the discard.
            for (uint8_t* p : free_)
                (void)::madvise(p, buf_size_, MADV_DONTNEED);
        }
        return err_;
    }

private:
    static uint64_t WriterCapacity(size_t bytes, int buffers) {
        if (buffers <= 0) return 0;
        if (bytes > UINT64_MAX / static_cast<uint64_t>(buffers))
            throw std::overflow_error("writer capacity overflow");
        return bytes * static_cast<uint64_t>(buffers);
    }
    struct Item { int fd; uint8_t* buf; size_t n; off_t offset; };
    inline static std::atomic<size_t> g_learned_depth{4};
    static constexpr size_t kAdaptWindow = 8;

    // ---- positional mode -------------------------------------------------
    void PumpLocked() {
        while (submitted_ < depth_limit_ && !queue_.empty()) {
            const Item it = queue_.front();
            queue_.pop_front();
            ++submitted_;
            PageWritePool::Request r;
            r.fd = it.fd; r.buf = it.buf; r.n = it.n; r.off = it.offset;
            r.io_class = io_class_;
            r.done = &AsyncPageWriter::OnPoolDone;
            r.ctx = this;
            r.submit_ns = PageWritePool::NowNs();
            r.retry_context = retry_context_;
            r.retry_job = retry_job_;
            r.max_transfer_bytes = max_transfer_bytes_;
            PageWritePool::Instance().Enqueue(r);
        }
    }
    static void OnPoolDone(void* ctx, const PageWritePool::Request& r, int err) {
        static_cast<AsyncPageWriter*>(ctx)->Complete(r, err);
    }
    void Complete(const PageWritePool::Request& r, int err) {
        if (optional_io_) optional_io_->Release(r.n, ScanCompactionPressure::kWrite);
        // I/O has completed and no producer owns this buffer (see Run()).
        if (recycle_ == RecyclePolicy::kReuseUntilDrain)
            std::memset(r.buf, 0, r.n);
        else
            (void)::madvise(r.buf, buf_size_, MADV_DONTNEED);
        const uint64_t now = PageWritePool::NowNs();
        std::lock_guard<std::mutex> l(m_);
        if (err && !err_) err_ = err;
        free_.push_back(r.buf);
        --inflight_;
        --submitted_;
        if (!err) AdaptLocked(r.n, now);
        PumpLocked();
        // Notify under the mutex: the destructor and Drain wait on cv_done_
        // and must not observe inflight_==0 while this callback still runs.
        cv_free_.notify_one();
        cv_done_.notify_all();
    }
    // Hill-climb on completed bytes per second. Depth moves one step per
    // window, continuing in the direction that raised throughput and
    // reversing when it fell; a flat window probes upward periodically.
    void AdaptLocked(size_t bytes, uint64_t now) {
        if (window_start_ns_ == 0) { window_start_ns_ = now; return; }
        window_bytes_ += bytes;
        if (++window_n_ < kAdaptWindow) return;
        const uint64_t dt = now > window_start_ns_ ? now - window_start_ns_ : 1;
        const double rate = static_cast<double>(window_bytes_) * 1e9 / static_cast<double>(dt);
        if (last_rate_ <= 0) {
            if (depth_limit_ < depth_cap_) { ++depth_limit_; last_step_ = 1; }
        } else if (rate > last_rate_ * 1.05) {
            if (last_step_ >= 0) { if (depth_limit_ < depth_cap_) ++depth_limit_; last_step_ = 1; }
            else { if (depth_limit_ > 1) --depth_limit_; last_step_ = -1; }
        } else if (rate < last_rate_ * 0.95) {
            if (last_step_ > 0) { if (depth_limit_ > 1) --depth_limit_; last_step_ = -1; }
            else { if (depth_limit_ < depth_cap_) ++depth_limit_; last_step_ = 1; }
        } else {
            last_step_ = 0;
            if (++flat_windows_ >= 8) {
                flat_windows_ = 0;
                if (depth_limit_ < depth_cap_) { ++depth_limit_; last_step_ = 1; }
            }
        }
        max_depth_seen_ = std::max(max_depth_seen_, depth_limit_);
        g_learned_depth.store(depth_limit_, std::memory_order_relaxed);
        last_rate_ = rate;
        window_bytes_ = 0;
        window_n_ = 0;
        window_start_ns_ = now;
    }

    // ---- sequential mode -------------------------------------------------
    void Run() {
        IoRetryScope retry_scope(retry_context_, retry_job_);
        NameCurrentThreadStack();
        for (;;) {
            Item it{};
            {
                std::unique_lock<std::mutex> l(m_);
                cv_work_.wait(l, [this] { return !queue_.empty() || stop_; });
                if (queue_.empty()) return;  // stop_ and nothing left
                it = queue_.front();
                queue_.pop_front();
            }
            int e = 0;
            size_t off = 0;
            {
                IoScope io(io_class_, it.n, 1, max_transfer_bytes_);
                // ENVIRONMENTAL refusals BLOCK AND RETRY HERE, with the buffer
                // in hand — this is the only place these bytes still exist
                // (the old break path memset the buffer and returned it to the
                // pool, destroying the sole copy while callers had already
                // moved on: proceeding past a failed write is how a run's page
                // order — and everything fenced on it — would silently break).
                // Bug-class errnos abort at the fault site instead. See
                // io_retry.h for the taxonomy.
                uint64_t attempt = 0;
                try {
                  while (off < it.n) {
                    if (retry_context_ != nullptr) retry_context_->ThrowIfFailed();
                    if (InjectIoFailure("async-pwrite")) {
                        IoRetryBackoff("async-pwrite", errno ? errno : EIO, ++attempt);
                        continue;
                    }
                    ssize_t w = axiom::storage::write(it.fd, it.buf + off, it.n - off);
                    if (w < 0) {
                        const int err = errno ? errno : EIO;
                        if (IoErrnoIsBug(err)) {
                            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "io", [&](std::ostream& log) {
                                axiom::DiagnosticPrintf(log,
                                             "[async-pwrite] FATAL bug-class errno=%d at off=%zu/%zu\n",
                                             err, off, it.n);
                            });
                            std::abort();
                        }
                        IoRetryBackoff("async-pwrite", err, ++attempt);
                        continue;
                    }
                    if (w == 0) {
                        IoRetryBackoff("async-pwrite", EIO, ++attempt);
                        continue;
                    }
                    off += static_cast<size_t>(w);
                    attempt = 0;
                  }
                } catch (const IoShutdownError& failure) {
                    e = failure.code().value();
                }
                io.Settle(static_cast<ssize_t>(off));
            }
            if (optional_io_) optional_io_->Release(it.n, ScanCompactionPressure::kWrite);
            // I/O has completed and no producer owns this buffer. Reuse keeps
            // only already-written pages resident until Drain/destruction;
            // zeroing the submitted prefix never faults an untouched suffix.
            // This can raise observed RSS between seals, but stays inside the
            // caller's existing nbuf*buf_size allowance, with no new buffers.
            // Other users retain immediate discard and demand-zero refill.
            if (recycle_ == RecyclePolicy::kReuseUntilDrain)
                std::memset(it.buf, 0, it.n);
            else
                (void)::madvise(it.buf, buf_size_, MADV_DONTNEED);
            {
                std::lock_guard<std::mutex> l(m_);
                if (e && !err_) err_ = e;
                free_.push_back(it.buf);
                --inflight_;
            }
            cv_free_.notify_one();
            cv_done_.notify_all();
        }
    }

    size_t buf_size_;
    IoAccount::Class io_class_;
    const RecyclePolicy recycle_;
    const WriteMode mode_;
    IoRetryContext* retry_context_;
    IoRetryJob* retry_job_;
    const size_t max_transfer_bytes_;
    OptionalCompactionIo* optional_io_;
    OptionalCompactionIo::Capacity optional_capacity_;
    std::vector<uint8_t*> owned_;
    std::vector<uint8_t*> free_;
    std::deque<Item> queue_;
    mutable std::mutex m_;
    std::condition_variable cv_work_, cv_free_, cv_done_;
    std::thread thread_;
    int inflight_ = 0;
    int err_ = 0;
    bool stop_ = false;
    bool alloc_failed_ = false;
    // positional-mode state (all under m_)
    size_t submitted_ = 0;
    size_t depth_cap_ = 1;
    size_t depth_limit_ = 1;
    size_t max_depth_seen_ = 1;
    uint64_t window_start_ns_ = 0;
    uint64_t window_bytes_ = 0;
    size_t window_n_ = 0;
    double last_rate_ = 0;
    int last_step_ = 0;
    size_t flat_windows_ = 0;
};

// Pool depth: 4 x 64KB = 256KB per flush thread (constant, ~5MB at 20 threads).
// Enough for the device to always have work queued while the producer computes.
constexpr int kAsyncWriteBuffers = 4;


}  // namespace axiom
