#pragma once

// ─── Environmental I/O refusals BLOCK AND RETRY at the failed step ─────────
//
// Failure taxonomy (author ruling, 2026-08-05): nothing caused by US may
// fail — those are bugs and they abort loudly at the fault site. What remains
// is the ENVIRONMENT refusing a syscall (ENOSPC, EIO, a host-side storage
// hiccup — observed for real on this box: thin-pool refusals with 391 GiB
// free, cleared within seconds). Correctness cannot make a syscall succeed,
// and proceeding PAST a failed step would mis-order the protocol (seal ->
// publish -> remove; data before metadata; metadata before registration).
// So the failed step blocks and retries until the environment yields; the
// stall propagates as ordinary backpressure (tier caps -> pacing -> writers)
// and everything resumes in order during ordinary operation. Explicit
// terminal close may instead drain the affected database and report its
// original error. That path retains durable inputs, joins every borrowed
// owner, and never reports a successful durability boundary.
//
// Retry granularity is the smallest step that is idempotent FROM MEMORY:
// a raw O_DIRECT write retries with its buffer in hand; a buffered metadata
// file retries by REWRITING the whole file (after a failed fsync the kernel
// may have dropped the dirty pages and marked them clean — retrying the
// fsync alone can report success without durability).
//
// Errno classification: EBADF/EFAULT and (on our own live files) ENOENT are
// impossible by construction — lifecycle bugs, not weather. Callers abort on
// those instead of retrying; see IoErrnoIsBug.

#include <atomic>
#include "storage_io.h"
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <mutex>
#include <system_error>
#include <sys/statvfs.h>

namespace axiom {

// A terminal close can report an environmental refusal instead of waiting
// forever for storage to recover. Ordinary operation retains the retry policy
// below. This owner must outlive all of its queued requests and their joins;
// it never stops a shared worker pool or turns a failed write into success.
class IoShutdownError : public std::system_error {
public:
    explicit IoShutdownError(int error)
        : std::system_error(error, std::system_category(),
                            "storage refused I/O during terminal close") {}
};

// A healthy terminal close stops only speculative disk maintenance, after its
// final memory flush succeeds. This is never an I/O error or a failed write.
class CompactionStopped : public std::exception {
public:
    const char* what() const noexcept override { return "terminal compaction stop"; }
};

class IoRetryContext {
public:
    using TestFault = int (*)(void*, const char*);
    // Install only while the fixture owns an idle database; callback storage
    // must outlive every joined request. Production leaves this hook null.
    void SetTestFault(TestFault fault, void* argument) noexcept {
        test_argument_.store(argument, std::memory_order_relaxed);
        test_fault_.store(fault, std::memory_order_release);
    }
    int InjectForTesting(const char* site) const noexcept {
        const auto fault = test_fault_.load(std::memory_order_acquire);
        return fault ? fault(test_argument_.load(std::memory_order_relaxed), site) : 0;
    }
    void NotifyForTesting(const char* event) const noexcept {
        // A publication notification can arm a later syscall refusal; it is
        // never itself an I/O failure or a production cancellation boundary.
        if (InjectForTesting(event) != 0) std::abort();
    }
    void BeginClose() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing_.store(true, std::memory_order_release);
        }
        changed_.notify_all();
    }
    int error() const noexcept { return error_.load(std::memory_order_acquire); }
    bool closing() const noexcept { return closing_.load(std::memory_order_acquire); }
    void RequestCompactionStop() noexcept {
        if (!closing()) std::abort();
        compaction_stop_.store(true, std::memory_order_release);
    }
    bool compaction_stopped() const noexcept {
        return compaction_stop_.load(std::memory_order_acquire);
    }
    bool terminal_routing_stop() const noexcept { return error() != 0 || compaction_stopped(); }
    void ThrowIfCompactionStopped() const {
        ThrowIfFailed(); // an actual storage refusal always takes priority
        if (compaction_stopped()) throw CompactionStopped();
    }
    void RecordCloseError(int error) noexcept {
        if (!closing() || error == 0) std::abort();
        int expected = 0;
        error_.compare_exchange_strong(expected, error, std::memory_order_acq_rel);
    }
    size_t retrying_requests() const noexcept {
        return retrying_.load(std::memory_order_acquire);
    }
    void ThrowIfFailed() const {
        if (const int failure = error()) throw IoShutdownError(failure);
    }
    void Wait(int error, std::chrono::milliseconds delay) {
        std::unique_lock<std::mutex> lock(mutex_);
        retrying_.fetch_add(1, std::memory_order_release);
        struct Waiting {
            std::atomic<size_t>& count;
            ~Waiting() { count.fetch_sub(1, std::memory_order_release); }
        } waiting{retrying_};
        if (!changed_.wait_for(lock, delay, [this] { return closing(); })) return;
        RecordCloseError(error);
        throw IoShutdownError(error_.load(std::memory_order_acquire));
    }
private:
    std::atomic<int> error_{0};
    std::atomic<size_t> retrying_{0};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::atomic<bool> closing_{false};
    std::atomic<bool> compaction_stop_{false};
    std::atomic<TestFault> test_fault_{nullptr};
    std::atomic<void*> test_argument_{nullptr};
};

inline thread_local IoRetryContext* current_io_retry_context = nullptr;

class IoRetryScope {
public:
    explicit IoRetryScope(IoRetryContext* context) noexcept
        : previous_(current_io_retry_context) {
        current_io_retry_context = context;
    }
    ~IoRetryScope() { current_io_retry_context = previous_; }
    IoRetryScope(const IoRetryScope&) = delete;
    IoRetryScope& operator=(const IoRetryScope&) = delete;
private:
    IoRetryContext* previous_;
};

inline bool IoErrnoIsBug(int err) {
    return err == EBADF || err == EFAULT;
}

// TEST-ONLY: AXIOM_INJECT_IO_FAILS=N makes the next N attempts at retryable
// I/O sites fail with a simulated EIO before touching the device, proving
// the block-and-recover behavior end to end (the only failure class no
// organic gate can produce on demand). AXIOM_INJECT_IO_SITES=a,b restricts
// firing to sites whose name contains one of the comma-separated substrings
// — without it, the flush writers' first N pwrites consume the whole budget
// before any merge-path site is reached (measured: 50/50 at async-pwrite).
// Announces itself at arm time — a check you cannot observe having run is
// not a check. Default: inert.
inline bool InjectIoFailure(const char* site) {
    if (current_io_retry_context != nullptr) {
        if (const int error = current_io_retry_context->InjectForTesting(site)) {
            errno = error;
            return true;
        }
    }
    static std::atomic<long> budget{[] {
        const char* e = std::getenv("AXIOM_INJECT_IO_FAILS");
        const long v = e != nullptr ? std::strtol(e, nullptr, 10) : 0L;
        if (v > 0) {
            const char* s = std::getenv("AXIOM_INJECT_IO_SITES");
            std::fprintf(stderr,
                         "[io-inject] armed: next %ld retryable I/O attempts fail (EIO)"
                         " sites=%s\n", v, s != nullptr ? s : "*");
        }
        return v > 0 ? v : 0L;
    }()};
    if (budget.load(std::memory_order_relaxed) <= 0) return false;
    // Per-site fire cap (default 4, AXIOM_INJECT_IO_PER_SITE to override):
    // the retry loop consumes one injection per ATTEMPT, so without a cap the
    // first hot site eats the whole budget as one long outage (measured: all
    // 40 fires at cmp-pread, ~30s continuous, other sites never exercised).
    // Site identity is the literal's pointer — one slot per call site.
    static const long per_site_cap = [] {
        const char* e = std::getenv("AXIOM_INJECT_IO_PER_SITE");
        const long v = e != nullptr ? std::strtol(e, nullptr, 10) : 4L;
        return v > 0 ? v : 4L;
    }();
    {
        constexpr size_t kMaxSites = 32;
        static std::atomic<const char*> slot_site[kMaxSites];
        static std::atomic<long> slot_count[kMaxSites];
        size_t i = 0;
        for (; i < kMaxSites; ++i) {
            const char* cur = slot_site[i].load(std::memory_order_acquire);
            if (cur == site) break;
            if (cur == nullptr) {
                const char* expected = nullptr;
                if (slot_site[i].compare_exchange_strong(expected, site,
                                                         std::memory_order_acq_rel))
                    break;
                if (expected == site) break;
            }
        }
        if (i < kMaxSites &&
            slot_count[i].fetch_add(1, std::memory_order_relaxed) >= per_site_cap)
            return false;
    }
    static const char* const site_filter = std::getenv("AXIOM_INJECT_IO_SITES");
    if (site_filter != nullptr) {
        bool match = false;
        const char* p = site_filter;
        while (*p != '\0' && !match) {
            const char* comma = std::strchr(p, ',');
            const size_t len = comma != nullptr ? static_cast<size_t>(comma - p)
                                                : std::strlen(p);
            if (len > 0) {
                const std::string tok(p, len);
                if (std::strstr(site, tok.c_str()) != nullptr) match = true;
            }
            p = comma != nullptr ? comma + 1 : p + len;
        }
        if (!match) return false;
    }
    if (budget.fetch_sub(1, std::memory_order_relaxed) > 0) {
        std::fprintf(stderr, "[io-inject] injected EIO at %s\n", site);
        errno = EIO;
        return true;
    }
    return false;
}

// One blocking-retry step: rate-limited loud logging (attempts 1..4, then
// every power of two), ENOSPC forensics (statvfs convicted the host once
// already — f_bavail=391.62 GiB at a refused write, 2026-07-23), exponential
// backoff 10ms -> 1s cap. The caller loops. Only an explicitly closing owner
// may interrupt the retry; its error must propagate through drain/publication.
inline void IoRetryBackoff(const char* site, int err, uint64_t attempt,
                           const char* statvfs_path = nullptr) {
    if (attempt <= 4 || (attempt & (attempt - 1)) == 0) {
        std::fprintf(stderr,
                     "[io-retry] %s errno=%d (%s) attempt=%llu — blocking until the "
                     "environment yields\n",
                     site, err, std::strerror(err),
                     static_cast<unsigned long long>(attempt));
        if (err == ENOSPC && statvfs_path != nullptr) {
            struct statvfs v {};
            if (axiom::storage::statvfs(statvfs_path, &v) == 0) {
                const double gib = static_cast<double>(v.f_frsize) / (1ull << 30);
                std::fprintf(stderr,
                             "[io-retry] ENOSPC forensics: f_bavail=%.2f GiB f_bfree=%.2f GiB "
                             "f_ffree=%llu\n",
                             static_cast<double>(v.f_bavail) * gib,
                             static_cast<double>(v.f_bfree) * gib,
                             static_cast<unsigned long long>(v.f_ffree));
            }
        }
    }
    const uint64_t shift = attempt < 7 ? attempt : 7;
    const auto delay = std::chrono::milliseconds(10ull << shift);
    if (current_io_retry_context != nullptr)
        current_io_retry_context->Wait(err, delay);
    else
        std::this_thread::sleep_for(delay);
}

}  // namespace axiom
