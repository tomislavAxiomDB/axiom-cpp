#pragma once
// PER-THREAD io_uring FOR FOREGROUND PAGE READS.
//
// THE PUBLIC INTERFACE DOES NOT CHANGE. UringRead::Pread() has pread(2)'s exact
// contract -- synchronous, returns the byte count, sets errno on failure -- so
// Database::ReadBucketPage and Database::Get keep their signatures and their
// blocking semantics. What changes is only HOW the read is issued and harvested:
// the calling thread does its CPU work, hands the read to a ring, and pulls its
// own completion off the ring instead of sleeping in a syscall.
//
// WHY A RING PER THREAD AND NOT A SHARED POOL. A shared pool re-introduces the
// exact cross-thread handoff and wakeup this is meant to remove: the submitter
// would enqueue, sleep, and be woken by a poller thread, which is strictly more
// work than the kernel waking a blocked pread directly. fio's fastest arms on
// this device are also per-thread (x8 qd1 = 96,366 iops).
//
// THREE HARVEST MODES, all switchable at runtime so one binary serves every arm
// of an A/B and no compile lands mid-measurement:
//   AXIOM_URING_READ=1      enable the ring at all (default OFF -> plain pread,
//                           so the flag-off path is byte-identical to before)
//   AXIOM_URING_SPIN_US=N   busy-poll the completion queue for up to N us before
//                           falling back to a blocking wait. N=0 always blocks.
//                           This is the term that can actually shrink observed
//                           latency: it removes the sleep/wake round trip from
//                           the read, which no submission change can do.
//   AXIOM_URING_SQPOLL=1    kernel-side SQ polling: submission costs no syscall.
//   AXIOM_URING_IOPOLL=1    device-side completion polling (needs O_DIRECT; the
//                           pages here are O_DIRECT 4KiB, and fio --hipri
//                           reached 99,979 iops on this virtio-blk device, so it
//                           is supported).
//
// COMPLETIONS ARE NEVER LEFT ON THE RING (2026-09-06). io_uring_enter(GETEVENTS)
// returns -EINTR when a signal lands on the waiting thread -- a ptrace attach
// (gdb, strace), SIGSTOP/SIGCONT, a profiler -- and the kernel does not restart
// it. An earlier version treated that as a failed read and returned with the
// completion still queued; every later batch on that thread then paired one
// stale completion with one of its own left behind, so one request per scan
// failed forever and pages landed in the wrong slab (1B Workload E, 1.16M
// "[scan] read failure on leased run" lines and 4,332 garbage entry-page
// headers the second a debugger attached). Waits now retry EINTR, every
// completion carries the generation of the batch that issued it and is checked,
// and a batch never returns before all of its completions are consumed.
// tests/test_uring_eintr.cpp storms the scan threads with signals.
//
// An unavailable ring or a never-accepted submission falls back to plain pread
// on the same fd/buffer/offset. Already accepted or SQPOLL-published reads retain
// their buffers until their own completions are consumed. Environmental
// completion-transport refusals back off and retry, never producing a false miss.
#include <liburing.h>
#include "storage_io.h"
#include "read_stage_timing.h"
#include "io_retry.h"

#include <cerrno>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <unistd.h>

namespace axiom {

class UringRead {
    friend struct UringReadTestPeer;
public:
    // Reuse the established submission window for callers' bounded workspaces.
    // This exposes the existing depth; it does not add another batch setting.
    static constexpr size_t BatchWindow() { return kRingDepth; }
    static bool Enabled() {
        static const bool on = [] {
            const char* e = std::getenv("AXIOM_URING_READ");
            return e && e[0] == '1';
        }();
        return on;
    }

    // ─── BATCHED READS FOR RANGE SCANS ───
    // A scan needs one page group from EVERY visible run before it can merge a
    // single record, so issuing them one blocking pread at a time costs R
    // device round trips per scan. PreadBatch submits all of them on the
    // calling thread's ring in one io_uring_submit and harvests all of them,
    // so the wait is one round trip plus the slowest completion. Same
    // per-thread ring as Pread (no cross-thread handoff), same fallback rule:
    // if the ring is unavailable every request degrades to a plain pread and
    // the contract still holds. Default ON for scans; AXIOM_SCAN_URING=0 is
    // the A/B arm that issues the identical requests sequentially.
    struct Request {
        int fd = -1;
        void* buf = nullptr;
        size_t len = 0;
        off_t off = 0;
        ssize_t result = -1;   // pread(2) semantics: nonnegative bytes or -1
    };
private:
    struct OverlapWork {
        void (*function)(void*) noexcept = nullptr;
        void* context = nullptr;
        void Run() noexcept {
            if (!function) return;
            const auto call = function;
            function = nullptr;
            call(context);
        }
    };
public:
    static bool BatchEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("AXIOM_SCAN_URING");
            return !(e && e[0] == '0');
        }();
        return on;
    }
    // Integrity failure is separate from an ordinary read errno: a caller
    // must not expose a cached/speculative prefix or issue a later wave after
    // an unidentified completion. The explicit owner is never taken from TLS.
    static void PreadBatch(Request* reqs, size_t n, const DiagnosticContext* diagnostics = nullptr,
                           bool* integrity_failure = nullptr, IoRetryContext* completion_owner = nullptr) {
        PreadBatchWithWork(reqs, n, nullptr, nullptr, diagnostics, integrity_failure, completion_owner);
    }
    // Execute independent CPU preparation once after the first actual submit,
    // before waiting for its completions. The callback must not use this
    // thread's ring or throw. All requests still drain before this returns;
    // fallback/empty batches execute the work once without promising overlap.
    static void PreadBatchWithWork(Request* reqs, size_t n,
                                  void (*function)(void*) noexcept, void* context,
                                  const DiagnosticContext* diagnostics = nullptr,
                                  bool* integrity_failure = nullptr, IoRetryContext* completion_owner = nullptr) {
        if (integrity_failure) *integrity_failure = false;
        AXIOM_READ_STAGE_SCOPE(extent_stage, RawExtentMapping);
        OverlapWork work{function, context};
        bool pooled = false;
        for (size_t i = 0; i < n; ++i) pooled |= storage::IsPoolFd(reqs[i].fd);
        if (!pooled) {
            const bool intact = PreadBatchNativeImpl(reqs, n, work, diagnostics, completion_owner);
            if (integrity_failure) *integrity_failure = !intact;
            return;
        }
        // Keep the same bounded ring depth and batch concurrency. Logical
        // requests crossing fragmented extents continue in subsequent waves;
        // never pass virtual fds or logical offsets to the kernel.
        for (size_t base = 0; base < n; base += kRingDepth) {
            const size_t count = std::min<size_t>(kRingDepth, n - base);
            std::array<size_t, kRingDepth> done{}, owners{};
            std::array<bool, kRingDepth> finished{};
            std::array<Request, kRingDepth> pieces{};
            for (;;) {
                size_t active = 0;
                for (size_t i = 0; i < count; ++i) {
                    if (finished[i]) continue;
                    auto& q = reqs[base + i];
                    storage::ReadExtent extent;
                    for (;;) {
                        if (!storage::MapRead(q.fd, q.off + done[i], q.len - done[i], extent)) {
                            q.result = -1; finished[i] = true; break;
                        }
                        if (!extent.bytes || !extent.zero) break;
                        std::memset(static_cast<char*>(q.buf) + done[i], 0, extent.bytes);
                        done[i] += extent.bytes;
                    }
                    if (finished[i]) continue;
                    if (!extent.bytes) { q.result = done[i]; finished[i] = true; continue; }
                    owners[active] = i;
                    pieces[active++] = {extent.fd, static_cast<char*>(q.buf) + done[i], extent.bytes, extent.offset, -1};
                }
                if (!active) break;
                if (!PreadBatchNativeImpl(pieces.data(), active, work, diagnostics, completion_owner)) {
                    // All accepted physical pieces drained, but no subsequent
                    // extent or logical batch may publish partial success.
                    FailRequests(reqs, n);
                    if (integrity_failure) *integrity_failure = true;
                    return;
                }
                for (size_t piece = 0; piece < active; ++piece) {
                    const size_t i = owners[piece]; auto& q = reqs[base + i];
                    const auto result = pieces[piece].result;
                    if (result < 0) { q.result = -1; finished[i] = true; continue; }
                    done[i] += static_cast<size_t>(result);
                    if (done[i] == q.len || size_t(result) < pieces[piece].len) {
                        q.result = done[i]; finished[i] = true;
                    }
                }
            }
        }
        work.Run();
    }
    static void PreadBatchNative(Request* reqs, size_t n, const DiagnosticContext* diagnostics = nullptr,
                                 bool* integrity_failure = nullptr, IoRetryContext* completion_owner = nullptr) {
        OverlapWork work;
        const bool intact = PreadBatchNativeImpl(reqs, n, work, diagnostics, completion_owner);
        if (integrity_failure) *integrity_failure = !intact;
    }
private:
    static void FailRequests(Request* reqs, size_t n) noexcept {
        for (size_t i = 0; i < n; ++i) reqs[i].result = -1;
        errno = EILSEQ;
    }
    static bool PreadBatchNativeImpl(Request* reqs, size_t n, OverlapWork& work,
                                     const DiagnosticContext* diagnostics, IoRetryContext* completion_owner) {
        AXIOM_READ_STAGE_SCOPE(native_stage, ReadSubmission);
        if (n == 0) { work.Run(); return true; }
        Ring& r = Tl();
        if (!BatchEnabled() || !r.ok) {
            AXIOM_READ_STAGE_BATCH_ISSUED(reqs, n, false);
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
            work.Run();
            for (size_t i = 0; i < n; ++i)
                reqs[i].result = axiom::storage::pread(reqs[i].fd, reqs[i].buf, reqs[i].len, reqs[i].off);
            return true;
        }
        size_t issued = 0;
        int completion_error = 0;
        while (issued < n) {
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadSubmission);
            // One ring-depth group at a time; a scan touching more runs than
            // the depth simply takes several submissions.
            const uint64_t seq = NextSequence(r);
            size_t group = 0;
            while (issued + group < n && group < kRingDepth) {
                io_uring_sqe* sqe = io_uring_get_sqe(&r.ring);
                if (sqe == nullptr) break;
                Request& q = reqs[issued + group];
                io_uring_prep_read(sqe, q.fd, q.buf, static_cast<unsigned>(q.len), q.off);
                io_uring_sqe_set_data64(sqe, Tag(seq, issued + group));
                ++group;
            }
            if (group == 0) {
                AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, 1, false);
                AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
                // Ring full or unavailable: finish this one synchronously.
                work.Run();
                Request& q = reqs[issued];
                q.result = axiom::storage::pread(q.fd, q.buf, q.len, q.off);
                ++issued;
                continue;
            }
            const Submission submission = SubmitAll(r, group);
            if (submission.owned < group) {
                // A short successful submit followed by a refusal still owns
                // its accepted prefix. Only that prefix may be harvested:
                // WaitGroup would submit the rejected suffix as a side effect.
                AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, submission.owned, true);
                AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued + submission.owned,
                                             group - submission.owned, false);
                AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
                work.Run();
                const bool intact = HarvestAcceptedGroup(r, reqs, issued, submission.owned,
                    seq, completion_error, diagnostics, completion_owner);
                // Every accepted read has now relinquished its caller buffer.
                // The remaining SQEs were never accepted or published to an
                // SQPOLL owner, so teardown only discards unused submissions.
                ResetRing(r);
                if (!intact) { FailRequests(reqs, n); return false; }
                for (size_t i = submission.owned; i < group; ++i) {
                    Request& q = reqs[issued + i];
                    q.result = axiom::storage::pread(q.fd, q.buf, q.len, q.off);
                }
                issued += group;
                if (!r.ok) {
                    AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, n - issued, false);
                    for (size_t i = issued; i < n; ++i)
                        reqs[i].result = axiom::storage::pread(reqs[i].fd, reqs[i].buf, reqs[i].len, reqs[i].off);
                    if (completion_error != 0) errno = completion_error;
                    return true;
                }
                continue;
            }
            AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, group, true);
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
            work.Run();
            // HARVEST EXACTLY THIS GROUP. Every completion we submitted is
            // taken off the ring before this returns, whatever it takes: a
            // request that returns early would leave completions queued, and
            // the next batch would then pair one stale completion with one of
            // its own left behind, failing one request per wave forever and
            // landing bytes in the wrong slab (see the header comment).
            // Nothing consumes an individual page before this whole group
            // drains. Ask the kernel for that actual completion count once,
            // instead of sleeping and waking at each intermediate CQE. CPU
            // overlap above still executes immediately after submission.
            WaitGroup(r, static_cast<unsigned>(group), diagnostics);
            if (!HarvestAcceptedGroup(r, reqs, issued, group, seq, completion_error,
                                      diagnostics, completion_owner)) {
                FailRequests(reqs, n);
                return false;
            }
            issued += group;
        }
        // Successful cleanup/fallback syscalls need not preserve errno. Keep
        // a kernel failure visible even after ring reset or a successful suffix.
        if (completion_error != 0) errno = completion_error;
        return true;
    }

public:
    // pread(2)-identical contract.
    static ssize_t Pread(int fd, void* buf, size_t len, off_t off,
                         const DiagnosticContext* diagnostics = nullptr,
                         IoRetryContext* completion_owner = nullptr) {
        if (!storage::IsPoolFd(fd)) return PreadNative(fd, buf, len, off, diagnostics, completion_owner);
        size_t done = 0;
        while (done < len) {
            storage::ReadExtent extent;
            if (!storage::MapRead(fd, off + done, len - done, extent)) return -1;
            if (!extent.bytes) break;
            if (extent.zero) {
                std::memset(static_cast<char*>(buf) + done, 0, extent.bytes);
                done += extent.bytes; continue;
            }
            const auto result = PreadNative(extent.fd, static_cast<char*>(buf) + done, extent.bytes, extent.offset, diagnostics, completion_owner);
            if (result < 0) return -1;
            done += static_cast<size_t>(result);
            if (size_t(result) < extent.bytes) break;
        }
        return static_cast<ssize_t>(done);
    }
    static ssize_t PreadNative(int fd, void* buf, size_t len, off_t off,
                               const DiagnosticContext* diagnostics = nullptr,
                               IoRetryContext* completion_owner = nullptr) {
        AXIOM_READ_STAGE_SCOPE(native_stage, ReadSubmission);
        Ring& r = Tl();
        if (!r.ok) { AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait); return axiom::storage::pread(fd, buf, len, off); }

        io_uring_sqe* sqe = io_uring_get_sqe(&r.ring);
        if (sqe == nullptr) { AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait); return axiom::storage::pread(fd, buf, len, off); }
        const uint64_t seq = NextSequence(r);
        io_uring_prep_read(sqe, fd, buf, static_cast<unsigned>(len), off);
        io_uring_sqe_set_data64(sqe, Tag(seq, 0));

        const Submission submission = SubmitAll(r, 1);
        if (submission.owned == 0) {
            ResetRing(r);
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
            return axiom::storage::pread(fd, buf, len, off);
        }

        // The completion is ours and MUST be consumed before returning: the
        // buffer belongs to the caller and the ring must be empty for the next
        // read on this thread (same invariant as PreadBatch).
        AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
        // SQPOLL can observe a published SQE even when its wake syscall fails.
        // Retry that wake while retaining ownership; a CQE-only wait does not
        // wake the SQ thread. Never reset a ring which may own this buffer.
        if (!submission.complete) WaitGroup(r, 1, diagnostics);
        Request request{fd, buf, len, off, -1};
        int completion_error = 0;
        if (!HarvestAcceptedGroup(r, &request, 0, 1, seq, completion_error,
                                  diagnostics, completion_owner, true)) {
            errno = EILSEQ;
            return -1;
        }
        if (completion_error != 0) errno = completion_error;
        return request.result;
    }

private:
    static constexpr unsigned kRingDepth = 64;
    struct Ring {
        io_uring ring{};
        bool ok = false;
        // Per-thread submission generation. Every SQE's user_data carries the
        // generation of the batch that issued it (high 32 bits) and its index
        // within that batch (low 32 bits), so a completion is verifiably OURS.
        uint64_t batch_seq = 0;
        Ring() { Init(); }
        ~Ring() { if (ok) io_uring_queue_exit(&ring); }
        Ring(const Ring&) = delete;
        Ring& operator=(const Ring&) = delete;
        void Init() {
            unsigned flags = 0;
            if (EnvOn("AXIOM_URING_SQPOLL")) flags |= IORING_SETUP_SQPOLL;
            if (EnvOn("AXIOM_URING_IOPOLL")) flags |= IORING_SETUP_IOPOLL;
            // A synchronous point read has ONE read outstanding; a range scan's
            // first wave has one per visible run. The depth bounds one scan
            // submission, not a pipelining budget across scans.
            ok = io_uring_queue_init(kRingDepth, &ring, flags) == 0;
        }
    };

    static uint64_t NextSequence(Ring& r) {
        // Tags dedicate 32 bits to the generation. Every prior group is fully
        // drained, so wrapping that generation cannot alias an owned request.
        r.batch_seq = static_cast<uint32_t>(r.batch_seq + 1);
        return r.batch_seq;
    }

    static uint64_t Tag(uint64_t seq, size_t idx) {
        return (seq << 32) | static_cast<uint64_t>(idx & 0xFFFFFFFFu);
    }
    static uint64_t TagSeq(uint64_t data) { return data >> 32; }
    static size_t TagIndex(uint64_t data) { return static_cast<size_t>(data & 0xFFFFFFFFu); }

    static bool EnvOn(const char* n) {
        const char* e = std::getenv(n);
        return e && e[0] == '1';
    }

    static uint64_t SpinNs() {
        static const uint64_t v = [] {
            const char* e = std::getenv("AXIOM_URING_SPIN_US");
            const long us = e ? std::strtol(e, nullptr, 10) : 0;
            return us > 0 ? static_cast<uint64_t>(us) * 1000ull : 0ull;
        }();
        return v;
    }

    // One ring per thread, created on first use and torn down at thread exit.
    static Ring& Tl() {
        static thread_local Ring r;
        return r;
    }

    struct Submission {
        size_t owned = 0;
        bool complete = false;
    };

    // Ordinary rings own the positive accepted prefix, even if a later call
    // fails. SQPOLL instead owns every SQE published by liburing: the SQ thread
    // may consume it before (or despite an error from) the wake syscall. Its
    // submit return count is not an accurate accepted-request count.
    static Submission SubmitAll(Ring& r, size_t want) {
        const bool sqpoll = (r.ring.flags & IORING_SETUP_SQPOLL) != 0;
        const unsigned initial_published = r.ring.sq.sqe_head;
        size_t done = 0;
        int transient = 0;
        while (done < want) {
            const int sub = io_uring_submit(&r.ring);
            if (sqpoll) {
                done = static_cast<unsigned>(r.ring.sq.sqe_head - initial_published);
                if (done == want) return {done, sub >= 0};
            } else if (sub > 0) {
                done += static_cast<size_t>(sub);
            }
            // liburing cannot publish/accept more than this prepared group.
            if (done > want) std::abort();
            if (sub > 0) { transient = 0; continue; }
            if (sub == 0) { if (++transient > 1000) return {done, false}; Pause(); continue; }
            if (sub == -EINTR || sub == -EAGAIN || sub == -EBUSY) {
                if (++transient > 1000) return {done, false};
                Pause();
                continue;
            }
            return {done, false};
        }
        return {done, true};
    }

    // Consume only the owned prefix without submitting any prepared suffix.
    // Each distinct token proves that exactly one borrowed buffer is released.
    static bool HarvestAcceptedGroup(Ring& r, Request* reqs, size_t first,
                                     size_t count, uint64_t seq, int& completion_error,
                                     const DiagnosticContext* diagnostics,
                                     IoRetryContext* completion_owner, bool point = false) {
        uint64_t seen = 0;
        size_t harvested = 0;
        bool intact = true;
        for (;;) {
            io_uring_cqe* cqe = nullptr;
            if (harvested < count) {
                if (point) Harvest(r, &cqe, diagnostics);
                else WaitCqe(r, &cqe, diagnostics);
            } else {
                // Consume any already-ready extra completion even when it
                // follows the final authentic read. Never wait for nonexistent
                // work or resubmit a never-accepted suffix here.
                if (io_uring_peek_cqe(&r.ring, &cqe) != 0 || cqe == nullptr) break;
            }
            const uint64_t data = io_uring_cqe_get_data64(cqe);
            const size_t index = TagIndex(data);
            const bool valid = TagSeq(data) == seq && index >= first && index - first < count;
            const uint64_t bit = valid ? uint64_t{1} << (index - first) : 0;
            if (!valid || (seen & bit) != 0) {
                // This entry proves no release of an accepted caller buffer.
                // Publish the explicit owner's failure before continuing the
                // genuine drain. No exception may unwind borrowed memory.
                if (intact) CompletionIntegrityFailure(data, seq, diagnostics, completion_owner);
                intact = false;
                io_uring_cqe_seen(&r.ring, cqe);
                continue;
            }
            seen |= bit;
            ++harvested;
            const int result = cqe->res;
            io_uring_cqe_seen(&r.ring, cqe);
            // Normalize while the kernel result is identifiable, including
            // -EPERM == -1. An unrelated CQE never supplies this result.
            if (result < 0) {
                completion_error = -result;
                reqs[index].result = -1;
            } else {
                reqs[index].result = result;
            }
        }
        return intact;
    }

    // Blocks until one completion is available. -EINTR (a signal, a ptrace
    // attach, SIGSTOP/SIGCONT: the kernel does NOT restart io_uring_enter) and
    // -EAGAIN are retried indefinitely: our I/O is in flight into the caller's
    // buffers, so returning without it is never an option. Other environmental
    // failures keep those buffers owned while the completion transport retries.
    static void WaitCqe(Ring& r, io_uring_cqe** cqe, const DiagnosticContext* diagnostics) {
        int consecutive = 0;
        uint64_t backoffs = 0;
        for (;;) {
            *cqe = nullptr;
            const int rc = io_uring_wait_cqe(&r.ring, cqe);
            if (rc == 0 && *cqe != nullptr) return;
            if (rc == -EINTR || rc == -EAGAIN || rc == 0) { consecutive = 0; backoffs = 0; continue; }
            if (consecutive < 1000) ++consecutive;
            if (consecutive < 1000) { Pause(); continue; }
            RetryCompletionFailure("uring-wait-cqe", -rc, ++backoffs, diagnostics);
        }
    }

    // The ring has exactly this submitted group outstanding. Its CQ capacity
    // already exceeds the existing SQ depth, and no callback may reuse this
    // thread's ring. Returning early cannot help a caller which needs every
    // page, so retain all ready CQEs until the group is complete. No new batch
    // capacity, polling budget, timeout or worker is introduced.
    static void WaitGroup(Ring& r, unsigned count, const DiagnosticContext* diagnostics) {
        int consecutive = 0;
        uint64_t backoffs = 0;
        while (io_uring_cq_ready(&r.ring) < count) {
            const int rc = io_uring_submit_and_wait(&r.ring, count);
            if (rc >= 0 || rc == -EINTR || rc == -EAGAIN) {
                consecutive = 0;
                backoffs = 0;
                continue;
            }
            if (consecutive < 1000) ++consecutive;
            if (consecutive < 1000) { Pause(); continue; }
            RetryCompletionFailure("uring-wait-group", -rc, ++backoffs, diagnostics);
        }
    }

    static void RetryCompletionFailure(const char* site, int error, uint64_t attempt,
                                       const DiagnosticContext* diagnostics) {
        if (IoErrnoIsBug(error)) {
            LogFailure(diagnostics, [&](std::ostream& log) {
                DiagnosticPrintf(log, "[uring] FATAL: %s bug-class errno=%d with reads in flight\n",
                                 site, error);
            });
            std::abort();
        }
        // This scope exists only on the cold failure path. Terminal close may
        // interrupt data-file retry after its owners join, but must not throw
        // out of completion retry while the kernel still borrows caller memory.
        DiagnosticScope diagnostic_scope(diagnostics ? *diagnostics : current_diagnostic_context);
        IoRetryScope completion_retry(nullptr);
        IoRetryBackoff(site, error, attempt);
    }

    // Spin for the configured budget, then block (WaitCqe semantics).
    static void Harvest(Ring& r, io_uring_cqe** cqe, const DiagnosticContext* diagnostics) {
        const uint64_t budget = SpinNs();
        if (budget > 0) {
            // IOPOLL requires the ring to be pumped for completions to land at
            // all, so peek alone would spin forever; io_uring_submit_and_wait(0)
            // is the pump. For non-IOPOLL rings peek is sufficient and cheaper.
            const bool iopoll = EnvOn("AXIOM_URING_IOPOLL");
            struct timespec t0;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (;;) {
                if (iopoll) io_uring_submit_and_wait(&r.ring, 0);
                if (io_uring_peek_cqe(&r.ring, cqe) == 0 && *cqe != nullptr)
                    return;
                struct timespec t1;
                clock_gettime(CLOCK_MONOTONIC, &t1);
                const uint64_t el =
                    static_cast<uint64_t>(t1.tv_sec - t0.tv_sec) * 1000000000ull +
                    static_cast<uint64_t>(t1.tv_nsec - t0.tv_nsec);
                if (el >= budget) break;
                Pause();
            }
        }
        WaitCqe(r, cqe, diagnostics);
    }

    // The caller has harvested every accepted/published SQE before this call.
    // Only never-owned submissions may remain. queue_exit is not a completion
    // barrier and must never be used to release a still-borrowed read buffer.
    static void ResetRing(Ring& r) {
        if (r.ok) io_uring_queue_exit(&r.ring);
        r.ok = false;
        r.Init();
    }

    static void CompletionIntegrityFailure(uint64_t data, uint64_t seq,
                                           const DiagnosticContext* diagnostics,
                                           IoRetryContext* completion_owner) noexcept {
        if (completion_owner) completion_owner->BeginFailure(EILSEQ);
        const DiagnosticContext* owned = completion_owner ? &completion_owner->diagnostics() : diagnostics;
        LogFailure(owned, [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                "[uring] foreign, out-of-range or duplicate completion "
                "(tag seq=%llu idx=%llu, expected seq=%llu); "
                "retaining accepted buffers through authentic completion; reopen required\n",
                static_cast<unsigned long long>(TagSeq(data)),
                static_cast<unsigned long long>(TagIndex(data)),
                static_cast<unsigned long long>(seq));
        });
        if (completion_owner && completion_owner->abort_on_invariant_violation()) std::abort();
    }

    template<class Formatter>
    static void LogFailure(const DiagnosticContext* diagnostics, Formatter&& format) noexcept {
        if (diagnostics) diagnostics->Log(LogLevel::Error, "uring", std::forward<Formatter>(format));
        else LogCurrentDiagnostic(LogLevel::Error, "uring", std::forward<Formatter>(format));
    }

    static void Pause() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#else
        struct timespec ts{0, 1000};
        nanosleep(&ts, nullptr);
#endif
    }
};

}  // namespace axiom
