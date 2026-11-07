#pragma once

// ─── Environmental I/O refusals BLOCK AND RETRY at the failed step ─────────
//
// Retryable environmental refusals (ENOSPC, EIO, a host-side storage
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
// A nonretryable storage failure reports its errno through the same terminal
// owner/drain path. A true internal invariant reports EILSEQ; only an explicit
// per-owner diagnostic policy may abort. Apply the throwing helpers only at
// boundaries whose borrowed work and locks unwind safely, never blindly in a
// noexcept completion callback or an accounting destructor.

#include <atomic>
#include "storage_io.h"
#include "diagnostic.h"
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <mutex>
#include <system_error>
#include <utility>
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
                            "terminal storage failure") {}
};

// A healthy terminal close stops only speculative disk maintenance, after its
// final memory flush succeeds. This is never an I/O error or a failed write.
class CompactionStopped : public std::exception {
public:
    const char* what() const noexcept override { return "terminal compaction stop"; }
};

class IoRetryJob;

class IoRetryContext {
public:
    // Set during owner construction, before any work can borrow this context.
    void SetDiagnostics(DiagnosticContext diagnostics) noexcept { diagnostics_ = diagnostics; }
    const DiagnosticContext& diagnostics() const noexcept { return diagnostics_; }
    // Construction-only capability for work in this owner's storage namespace.
    // Foreign source/output files carry their own captured capability instead.
    void SetMaxTransferBytes(size_t bytes) noexcept { max_transfer_bytes_ = bytes; }
    size_t max_transfer_bytes() const noexcept { return max_transfer_bytes_; }
    void SetAbortOnInvariantViolation(bool enabled) noexcept {
        abort_on_invariant_violation_ = enabled;
    }
    bool abort_on_invariant_violation() const noexcept {
        return abort_on_invariant_violation_;
    }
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
    // An initiating terminal failure must publish its cause before waking a
    // retained retry. Otherwise that retry can replace the initiating errno
    // with its own cancellation error. Ordinary BeginClose deliberately has
    // no cause: its first refused pending operation still supplies the error.
    void BeginFailure(int failure) noexcept {
        if (failure == 0) std::abort();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            int expected = 0;
            error_.compare_exchange_strong(expected, failure, std::memory_order_acq_rel);
            closing_.store(true, std::memory_order_release);
        }
        changed_.notify_all();
    }
    int error() const noexcept { return error_.load(std::memory_order_acquire); }
    bool closing() const noexcept {
        // The cause is published first. A lock-free observer that sees it
        // must already consider the owner closing, before the flag store.
        return closing_.load(std::memory_order_acquire) || error() != 0;
    }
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
    int background_error() const noexcept {
        return background_error_.load(std::memory_order_acquire);
    }
    size_t failed_background_jobs() const noexcept {
        return failed_jobs_.load(std::memory_order_acquire);
    }
    bool background_requires_reopen() const noexcept {
        return background_reopen_.load(std::memory_order_acquire);
    }
    enum class ResumeResult { kReady, kBusy, kReopenRequired, kClosing, kTerminal };
    // Arm before testing a native admission predicate. The native owner lock
    // is released before Wait; no context callback acquires that owner lock.
    class AdmissionWait {
    public:
        explicit AdmissionWait(IoRetryContext& context) noexcept : context_(context) {
            context_.admission_waiters_.fetch_add(1, std::memory_order_seq_cst);
        }
        ~AdmissionWait() { context_.admission_waiters_.fetch_sub(1, std::memory_order_seq_cst); }
        AdmissionWait(const AdmissionWait&) = delete;
        AdmissionWait& operator=(const AdmissionWait&) = delete;
        uint64_t epoch() const noexcept {
            return context_.admission_epoch_.load(std::memory_order_acquire);
        }
        void Wait(uint64_t epoch) {
            std::unique_lock<std::mutex> lock(context_.mutex_);
            context_.changed_.wait(lock, [&] {
                return context_.admission_epoch_.load(std::memory_order_relaxed) != epoch ||
                       context_.background_error() || context_.error() || context_.closing();
            });
        }
    private:
        IoRetryContext& context_;
    };
    void NotifyAdmissionWaiters() noexcept {
        // Healthy releases do not serialize on a context-wide mutex. SC arm
        // precedes the native predicate check; an earlier release is observed
        // by that check, and a later release observes the armed waiter.
        if (admission_waiters_.load(std::memory_order_seq_cst) == 0) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            admission_epoch_.fetch_add(1, std::memory_order_release);
        }
        changed_.notify_all();
    }
    ResumeResult Resume() noexcept {
        ResumeResult result;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++wake_epoch_;
            admission_epoch_.fetch_add(1, std::memory_order_release);
            if (error()) result = ResumeResult::kTerminal;
            else if (closing()) result = ResumeResult::kClosing;
            else if (background_requires_reopen()) result = ResumeResult::kReopenRequired;
            else if (failed_jobs_.load(std::memory_order_relaxed)) result = ResumeResult::kBusy;
            else {
                background_error_.store(0, std::memory_order_release);
                result = ResumeResult::kReady;
            }
        }
        // Wake the retained failed step. A wake is not evidence of completion.
        changed_.notify_all();
        return result;
    }
    void ThrowIfFailed() const {
        if (const int failure = error()) throw IoShutdownError(failure);
    }
    void Wait(int error, std::chrono::milliseconds delay, IoRetryJob* job = nullptr) {
        uint64_t wake_epoch;
        { std::lock_guard<std::mutex> lock(mutex_); wake_epoch = wake_epoch_; }
        if (job) ReportJobFailure(*job, error);
        std::unique_lock<std::mutex> lock(mutex_);
        retrying_.fetch_add(1, std::memory_order_release);
        struct Waiting {
            std::atomic<size_t>& count;
            ~Waiting() { count.fetch_sub(1, std::memory_order_release); }
        } waiting{retrying_};
        changed_.wait_for(lock, delay, [this, wake_epoch] {
            return closing() || wake_epoch_ != wake_epoch;
        });
        if (!closing()) return;
        RecordCloseError(error);
        throw IoShutdownError(error_.load(std::memory_order_acquire));
    }
private:
    friend class IoRetryJob;
    void ReportJobFailure(IoRetryJob& job, int error) noexcept;
    void CompleteJob(IoRetryJob& job) noexcept;
    void AbandonJob(IoRetryJob& job) noexcept;
    DiagnosticContext diagnostics_;
    size_t max_transfer_bytes_ = 0;
    // Immutable after owner construction. No build-mode-dependent default or
    // process-global policy; only a cold invariant failure reads this field.
    bool abort_on_invariant_violation_ = false;
    std::atomic<int> error_{0};
    std::atomic<size_t> retrying_{0};
    // Separate from terminal close/WAL uncertainty. Only explicit successful
    // job completion removes a failed owner; only Resume clears the latch.
    std::atomic<int> background_error_{0};
    std::atomic<size_t> failed_jobs_{0};
    std::atomic<bool> background_reopen_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t wake_epoch_ = 0;
    std::atomic<uint64_t> admission_epoch_{0};
    std::atomic<size_t> admission_waiters_{0};
    std::atomic<bool> closing_{false};
    std::atomic<bool> compaction_stop_{false};
    std::atomic<TestFault> test_fault_{nullptr};
    std::atomic<void*> test_argument_{nullptr};
};

// One coordinator-owned token, borrowed by its already joined worker queues.
// It owns no records, buffers or metadata. All children must drain before this
// token dies. An exceptional/optional return is never assumed to be success.
class IoRetryJob {
public:
    explicit IoRetryJob(IoRetryContext& context) noexcept : context_(&context) {}
    ~IoRetryJob() { context_->AbandonJob(*this); }
    IoRetryJob(const IoRetryJob&) = delete;
    IoRetryJob& operator=(const IoRetryJob&) = delete;
    IoRetryContext* context() const noexcept { return context_; }
    void Complete() noexcept { context_->CompleteJob(*this); }
private:
    friend class IoRetryContext;
    IoRetryContext* context_;
    std::atomic<bool> failed_{false};
    bool completed_ = false; // context mutex; destruction follows all joins
};

inline void IoRetryContext::ReportJobFailure(IoRetryJob& job, int failure) noexcept {
    bool first = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (job.context_ != this) std::abort();
        if (!job.failed_.load(std::memory_order_relaxed)) {
            if (job.completed_) background_reopen_.store(true, std::memory_order_release);
            job.failed_.store(true, std::memory_order_release);
            failed_jobs_.fetch_add(1, std::memory_order_release);
            if (!background_error_.load(std::memory_order_relaxed))
                background_error_.store(failure ? failure : EIO, std::memory_order_release);
            admission_epoch_.fetch_add(1, std::memory_order_release);
            first = true;
        }
    }
    if (first) {
        changed_.notify_all();
        NotifyForTesting("background-job-failed");
    }
}

inline void IoRetryContext::CompleteJob(IoRetryJob& job) noexcept {
    if (job.failed_.load(std::memory_order_acquire))
        NotifyForTesting("background-job-before-complete");
    std::lock_guard<std::mutex> lock(mutex_);
    if (job.completed_) std::abort();
    job.completed_ = true;
    if (job.failed_.load(std::memory_order_relaxed)) {
        if (failed_jobs_.fetch_sub(1, std::memory_order_release) == 0) std::abort();
    }
}

inline void IoRetryContext::AbandonJob(IoRetryJob& job) noexcept {
    if (!job.failed_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (job.completed_) return;
    background_reopen_.store(true, std::memory_order_release);
    if (failed_jobs_.fetch_sub(1, std::memory_order_release) == 0) std::abort();
}

inline thread_local IoRetryContext* current_io_retry_context = nullptr;
inline thread_local IoRetryJob* current_io_retry_job = nullptr;

inline size_t CurrentIoMaxTransferBytes() noexcept {
    return current_io_retry_context ? current_io_retry_context->max_transfer_bytes() : 0;
}

class IoRetryScope {
public:
    explicit IoRetryScope(IoRetryContext* context) noexcept
        : IoRetryScope(context, context == current_io_retry_context ? current_io_retry_job : nullptr) {}
    IoRetryScope(IoRetryContext* context, IoRetryJob* job) noexcept
        : previous_(current_io_retry_context), previous_job_(current_io_retry_job),
          diagnostics_(context ? context->diagnostics() : DiagnosticContext{}) {
        if (job && job->context() != context) std::abort();
        current_io_retry_context = context;
        current_io_retry_job = context ? job : nullptr;
    }
    ~IoRetryScope() {
        current_io_retry_context = previous_;
        current_io_retry_job = previous_job_;
    }
    IoRetryScope(const IoRetryScope&) = delete;
    IoRetryScope& operator=(const IoRetryScope&) = delete;
private:
    IoRetryContext* previous_;
    IoRetryJob* previous_job_;
    DiagnosticScope diagnostics_;
};

// Lock ownership is unchanged. A contended pre-admission caller can park on
// the context event without an uninterruptible shared_mutex acquisition.
template<class Lock>
class IoAdmissionLock : public Lock {
public:
    template<class... Args>
    IoAdmissionLock(IoRetryContext& context, Args&&... args)
        : Lock(std::forward<Args>(args)...), context_(&context) {}
    IoAdmissionLock(IoAdmissionLock&& other) noexcept
        : Lock(std::move(static_cast<Lock&>(other))), context_(other.context_) {}
    ~IoAdmissionLock() { if (this->owns_lock()) unlock(); }
    void unlock() {
        Lock::unlock();
        context_->NotifyAdmissionWaiters();
    }
private:
    IoRetryContext* context_;
};

// A reported nonretryable error stops publication and leaves the existing
// joined owner boundary responsible for notifications and terminal cleanup.
// The explicit context form lets cold foreground branches bind their owner
// without adding TLS scope work to every healthy Get.
[[noreturn]] inline void FailIoTerminal(
    int error, const char* site, IoRetryContext* context = current_io_retry_context) {
    const int failure = error ? error : EIO;
    if (context) context->BeginFailure(failure);
    DiagnosticScope diagnostics(context ? context->diagnostics() : current_diagnostic_context);
    LogCurrentDiagnostic(LogLevel::Error, "io", [&](std::ostream& log) {
        DiagnosticPrintf(log, "[%s] terminal errno=%d; reopen required\n", site, failure);
    });
    throw IoShutdownError(failure);
}

[[noreturn]] inline void FailInvariant(
    const char* site, IoRetryContext* context = current_io_retry_context) {
    if (context) context->BeginFailure(EILSEQ);
    DiagnosticScope diagnostics(context ? context->diagnostics() : current_diagnostic_context);
    LogCurrentDiagnostic(LogLevel::Error, "invariant", [&](std::ostream& log) {
        DiagnosticPrintf(log, "[%s] invariant violation; reopen required\n", site);
    });
    if (context && context->abort_on_invariant_violation()) std::abort();
    throw IoShutdownError(EILSEQ);
}

// An unsuccessful durability barrier may consume a kernel writeback error.
// Retrying that barrier alone cannot prove the original bytes/names survived.
// Stop publication and use the existing terminal drain/reopen path instead.
[[noreturn]] inline void FailIoDurability(int error, const char* site) {
    const int failure = error ? error : EIO;
    if (current_io_retry_context) current_io_retry_context->BeginFailure(failure);
    LogCurrentDiagnostic(LogLevel::Error, "io", [&](std::ostream& log) {
        DiagnosticPrintf(log, "[%s] durability uncertain errno=%d; reopen required\n",
                         site, failure);
    });
    throw IoShutdownError(failure);
}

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
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "io", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[io-inject] armed: next %ld retryable I/O attempts fail (EIO)"
                             " sites=%s\n", v, s != nullptr ? s : "*");
            });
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
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "io", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[io-inject] injected EIO at %s\n", site);
        });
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
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Warn, "io", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[io-retry] %s errno=%d (%s) attempt=%llu — blocking until the "
                         "environment yields\n",
                         site, err, std::strerror(err),
                         static_cast<unsigned long long>(attempt));
        });
        if (err == ENOSPC && statvfs_path != nullptr) {
            struct statvfs v {};
            if (axiom::storage::statvfs(statvfs_path, &v) == 0) {
                const double gib = static_cast<double>(v.f_frsize) / (1ull << 30);
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Warn, "io", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[io-retry] ENOSPC forensics: f_bavail=%.2f GiB f_bfree=%.2f GiB "
                                 "f_ffree=%llu\n",
                                 static_cast<double>(v.f_bavail) * gib,
                                 static_cast<double>(v.f_bfree) * gib,
                                 static_cast<unsigned long long>(v.f_ffree));
                });
            }
        }
    }
    const uint64_t shift = attempt < 7 ? attempt : 7;
    const auto delay = std::chrono::milliseconds(10ull << shift);
    if (current_io_retry_context != nullptr)
        current_io_retry_context->Wait(err, delay, current_io_retry_job);
    else
        std::this_thread::sleep_for(delay);
}

}  // namespace axiom
