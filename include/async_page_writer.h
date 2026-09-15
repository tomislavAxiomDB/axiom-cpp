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
#include <sys/mman.h>
#include <unistd.h>

#include "io_account.h"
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
// HOW. One writer thread per flush drains a FIFO of filled buffers while the
// flush thread fills the next from a small pool. Ordering is preserved because
// there is a single consumer taking work FIFO — load-bearing, since these are
// sequential appends and the SSTable's page order defines its fence pointers.
// Buffers are zeroed by the writer before returning them to the pool, which
// also moves the per-page memset off the produce path.
//
// DURABILITY. Drain() must be called before any fsync, before closing an fd at
// an SSTable rollover, and before the final metadata is published: it blocks
// until every queued write has completed and returns the first errno seen, so
// no page can still be in flight when the run is declared durable.
class AsyncPageWriter {
public:
    enum class RecyclePolicy {
        kDiscardAfterWrite,
        kReuseUntilDrain,
    };

    // io_class attributes this instance's device writes: compaction output and
    // flush output share this class but are different workloads with different
    // latency consequences, and lumping them made the operating point unreadable.
    AsyncPageWriter(size_t buf_size, int nbuf,
                    IoAccount::Class io_class = IoAccount::kFlushWrite,
                    RecyclePolicy recycle = RecyclePolicy::kDiscardAfterWrite)
        : buf_size_(buf_size), io_class_(io_class), recycle_(recycle) {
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
            owned_.push_back(static_cast<uint8_t*>(p));
            free_.push_back(static_cast<uint8_t*>(p));
        }
        thread_ = std::thread([this] { Run(); });
    }
    ~AsyncPageWriter() {
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_work_.notify_all();
        if (thread_.joinable()) thread_.join();
        for (uint8_t* p : owned_) (void)::munmap(p, buf_size_);
    }
    AsyncPageWriter(const AsyncPageWriter&) = delete;
    AsyncPageWriter& operator=(const AsyncPageWriter&) = delete;

    bool alloc_failed() const { return alloc_failed_; }

    // A zeroed, 4096-aligned buffer to fill. Blocks only when every buffer is
    // still in flight — i.e. only when the device is genuinely behind.
    uint8_t* Acquire() {
        std::unique_lock<std::mutex> l(m_);
        cv_free_.wait(l, [this] { return !free_.empty(); });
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
        {
            std::lock_guard<std::mutex> l(m_);
            queue_.push_back(Item{fd, buf, nbytes});
            ++inflight_;
        }
        cv_work_.notify_one();
    }
    // Block until all queued writes finished; returns first errno, 0 if clean.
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
    struct Item { int fd; uint8_t* buf; size_t n; };
    void Run() {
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
                IoScope io(io_class_, it.n);
                // ENVIRONMENTAL refusals BLOCK AND RETRY HERE, with the buffer
                // in hand — this is the only place these bytes still exist
                // (the old break path memset the buffer and returned it to the
                // pool, destroying the sole copy while callers had already
                // moved on: proceeding past a failed write is how a run's page
                // order — and everything fenced on it — would silently break).
                // Bug-class errnos abort at the fault site instead. See
                // io_retry.h for the taxonomy.
                uint64_t attempt = 0;
                while (off < it.n) {
                    if (InjectIoFailure("async-pwrite")) {
                        IoRetryBackoff("async-pwrite", EIO, ++attempt);
                        continue;
                    }
                    ssize_t w = axiom::storage::write(it.fd, it.buf + off, it.n - off);
                    if (w < 0) {
                        const int err = errno ? errno : EIO;
                        if (IoErrnoIsBug(err)) {
                            std::fprintf(stderr,
                                         "[async-pwrite] FATAL bug-class errno=%d at off=%zu/%zu\n",
                                         err, off, it.n);
                            std::abort();
                        }
                        IoRetryBackoff("async-pwrite", err, ++attempt);
                        continue;
                    }
                    attempt = 0;
                    off += static_cast<size_t>(w);
                }
                io.Settle(static_cast<ssize_t>(off));
            }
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
    std::vector<uint8_t*> owned_;
    std::vector<uint8_t*> free_;
    std::deque<Item> queue_;
    std::mutex m_;
    std::condition_variable cv_work_, cv_free_, cv_done_;
    std::thread thread_;
    int inflight_ = 0;
    int err_ = 0;
    bool stop_ = false;
    bool alloc_failed_ = false;
};

// Pool depth: 4 x 64KB = 256KB per flush thread (constant, ~5MB at 20 threads).
// Enough for the device to always have work queued while the producer computes.
constexpr int kAsyncWriteBuffers = 4;


}  // namespace axiom
