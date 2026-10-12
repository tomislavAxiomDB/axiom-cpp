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
// FAILURE IS ALWAYS A FALLBACK, NEVER AN ERROR. If the ring cannot be created,
// no SQE is available, or submit fails, this returns a plain pread on the same
// fd/buffer/offset. A missing ring must never turn into a missing key.
#include <liburing.h>
#include "storage_io.h"
#include "read_stage_timing.h"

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
        ssize_t result = -1;   // pread(2) semantics; errno-negative on failure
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
    static void PreadBatch(Request* reqs, size_t n) {
        PreadBatchWithWork(reqs, n, nullptr, nullptr);
    }
    // Execute independent CPU preparation once after the first actual submit,
    // before waiting for its completions. The callback must not use this
    // thread's ring or throw. All requests still drain before this returns;
    // fallback/empty batches execute the work once without promising overlap.
    static void PreadBatchWithWork(Request* reqs, size_t n,
                                  void (*function)(void*) noexcept, void* context) {
        AXIOM_READ_STAGE_SCOPE(extent_stage, RawExtentMapping);
        OverlapWork work{function, context};
        bool pooled = false;
        for (size_t i = 0; i < n; ++i) pooled |= storage::IsPoolFd(reqs[i].fd);
        if (!pooled) { PreadBatchNativeImpl(reqs, n, work); return; }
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
                PreadBatchNativeImpl(pieces.data(), active, work);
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
    static void PreadBatchNative(Request* reqs, size_t n) {
        OverlapWork work;
        PreadBatchNativeImpl(reqs, n, work);
    }
private:
    static void PreadBatchNativeImpl(Request* reqs, size_t n, OverlapWork& work) {
        AXIOM_READ_STAGE_SCOPE(native_stage, ReadSubmission);
        if (n == 0) { work.Run(); return; }
        Ring& r = Tl();
        if (!BatchEnabled() || !r.ok) {
            AXIOM_READ_STAGE_BATCH_ISSUED(reqs, n, false);
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
            work.Run();
            for (size_t i = 0; i < n; ++i)
                reqs[i].result = axiom::storage::pread(reqs[i].fd, reqs[i].buf, reqs[i].len, reqs[i].off);
            return;
        }
        size_t issued = 0;
        while (issued < n) {
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadSubmission);
            // One ring-depth group at a time; a scan touching more runs than
            // the depth simply takes several submissions.
            const uint64_t seq = ++r.batch_seq;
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
            if (!SubmitAll(r, group)) {
                // Nothing of ours is in flight (the ring is drained between
                // groups), so the prepared-but-unsubmitted SQEs are discarded
                // with the ring and the group is served synchronously.
                ResetRing(r);
                AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, group, false);
                AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
                work.Run();
                for (size_t i = 0; i < group; ++i) {
                    Request& q = reqs[issued + i];
                    q.result = axiom::storage::pread(q.fd, q.buf, q.len, q.off);
                }
                issued += group;
                if (!r.ok) {
                    AXIOM_READ_STAGE_BATCH_ISSUED(reqs + issued, n - issued, false);
                    for (size_t i = issued; i < n; ++i)
                        reqs[i].result = axiom::storage::pread(reqs[i].fd, reqs[i].buf, reqs[i].len, reqs[i].off);
                    return;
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
            WaitGroup(r, static_cast<unsigned>(group));
            size_t harvested = 0;
            while (harvested < group) {
                io_uring_cqe* cqe = nullptr;
                WaitCqe(r, &cqe);
                const uint64_t data = io_uring_cqe_get_data64(cqe);
                if (TagSeq(data) != seq) FatalForeignCompletion(data, seq);
                const size_t idx = TagIndex(data);
                if (idx >= issued && idx < issued + group)
                    reqs[idx].result = cqe->res;
                io_uring_cqe_seen(&r.ring, cqe);
                ++harvested;
            }
            issued += group;
        }
        for (size_t i = 0; i < n; ++i) {
            if (reqs[i].result < -1) {   // io_uring negative errno -> pread form
                errno = static_cast<int>(-reqs[i].result);
                reqs[i].result = -1;
            }
        }
    }

public:
    // pread(2)-identical contract.
    static ssize_t Pread(int fd, void* buf, size_t len, off_t off) {
        if (!storage::IsPoolFd(fd)) return PreadNative(fd, buf, len, off);
        size_t done = 0;
        while (done < len) {
            storage::ReadExtent extent;
            if (!storage::MapRead(fd, off + done, len - done, extent)) return -1;
            if (!extent.bytes) break;
            if (extent.zero) {
                std::memset(static_cast<char*>(buf) + done, 0, extent.bytes);
                done += extent.bytes; continue;
            }
            const auto result = PreadNative(extent.fd, static_cast<char*>(buf) + done, extent.bytes, extent.offset);
            if (result < 0) return -1;
            done += static_cast<size_t>(result);
            if (size_t(result) < extent.bytes) break;
        }
        return static_cast<ssize_t>(done);
    }
    static ssize_t PreadNative(int fd, void* buf, size_t len, off_t off) {
        AXIOM_READ_STAGE_SCOPE(native_stage, ReadSubmission);
        Ring& r = Tl();
        if (!r.ok) { AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait); return axiom::storage::pread(fd, buf, len, off); }

        io_uring_sqe* sqe = io_uring_get_sqe(&r.ring);
        if (sqe == nullptr) { AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait); return axiom::storage::pread(fd, buf, len, off); }
        const uint64_t seq = ++r.batch_seq;
        io_uring_prep_read(sqe, fd, buf, static_cast<unsigned>(len), off);
        io_uring_sqe_set_data64(sqe, Tag(seq, 0));

        if (!SubmitAll(r, 1)) {
            ResetRing(r);
            AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
            return axiom::storage::pread(fd, buf, len, off);
        }

        // The completion is ours and MUST be consumed before returning: the
        // buffer belongs to the caller and the ring must be empty for the next
        // read on this thread (same invariant as PreadBatch).
        AXIOM_READ_STAGE_SWITCH(native_stage, ReadCompletionWait);
        io_uring_cqe* cqe = nullptr;
        Harvest(r, &cqe);
        const uint64_t data = io_uring_cqe_get_data64(cqe);
        if (TagSeq(data) != seq) FatalForeignCompletion(data, seq);
        const int res = cqe->res;
        io_uring_cqe_seen(&r.ring, cqe);
        if (res < 0) { errno = -res; return -1; }
        return static_cast<ssize_t>(res);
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

    // Submits `want` prepared SQEs, retrying the transient errnos. Returns
    // false only when the kernel refused outright (nothing was submitted).
    // io_uring_submit returns the count actually handed to the kernel; a short
    // count leaves the remainder in the SQ ring and the next call submits it.
    static bool SubmitAll(Ring& r, size_t want) {
        size_t done = 0;
        int transient = 0;
        while (done < want) {
            const int sub = io_uring_submit(&r.ring);
            if (sub > 0) { done += static_cast<size_t>(sub); transient = 0; continue; }
            if (sub == 0) { if (++transient > 1000) return false; Pause(); continue; }
            if (sub == -EINTR || sub == -EAGAIN || sub == -EBUSY) {
                if (++transient > 1000) return false;
                Pause();
                continue;
            }
            return false;
        }
        return true;
    }

    // Blocks until one completion is available. -EINTR (a signal, a ptrace
    // attach, SIGSTOP/SIGCONT: the kernel does NOT restart io_uring_enter) and
    // -EAGAIN are retried indefinitely: our I/O is in flight into the caller's
    // buffers, so returning without it is never an option. Any other error
    // leaves the ring unusable with I/O outstanding; there is no way to make
    // that safe, so it is fatal rather than a silently wrong read.
    static void WaitCqe(Ring& r, io_uring_cqe** cqe) {
        int consecutive = 0;
        for (;;) {
            *cqe = nullptr;
            const int rc = io_uring_wait_cqe(&r.ring, cqe);
            if (rc == 0 && *cqe != nullptr) return;
            if (rc == -EINTR || rc == -EAGAIN || rc == 0) { consecutive = 0; continue; }
            if (++consecutive < 1000) { Pause(); continue; }
            std::fprintf(stderr,
                "[uring] FATAL: io_uring_wait_cqe failed persistently rc=%d "
                "with reads in flight; cannot continue safely\n", rc);
            std::abort();
        }
    }

    // The ring has exactly this submitted group outstanding. Its CQ capacity
    // already exceeds the existing SQ depth, and no callback may reuse this
    // thread's ring. Returning early cannot help a caller which needs every
    // page, so retain all ready CQEs until the group is complete. No new batch
    // capacity, polling budget, timeout or worker is introduced.
    static void WaitGroup(Ring& r, unsigned count) {
        int consecutive = 0;
        while (io_uring_cq_ready(&r.ring) < count) {
            const int rc = io_uring_submit_and_wait(&r.ring, count);
            if (rc >= 0 || rc == -EINTR || rc == -EAGAIN) {
                consecutive = 0;
                continue;
            }
            if (++consecutive < 1000) { Pause(); continue; }
            std::fprintf(stderr,
                "[uring] FATAL: io_uring_submit_and_wait failed persistently rc=%d "
                "with reads in flight; cannot continue safely\n", rc);
            std::abort();
        }
    }

    // Spin for the configured budget, then block (WaitCqe semantics).
    static void Harvest(Ring& r, io_uring_cqe** cqe) {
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
        WaitCqe(r, cqe);
    }

    // Discards a ring that holds only unsubmitted SQEs (nothing in flight)
    // and creates a fresh one. Called only from the submit-failure path,
    // where that precondition holds by construction.
    static void ResetRing(Ring& r) {
        if (r.ok) io_uring_queue_exit(&r.ring);
        r.ok = false;
        r.Init();
    }

    [[noreturn]] static void FatalForeignCompletion(uint64_t data, uint64_t seq) {
        std::fprintf(stderr,
            "[uring] FATAL: completion from another batch (tag seq=%llu idx=%llu, "
            "expected seq=%llu): the per-thread ring lost a completion; "
            "continuing would deliver bytes to the wrong buffer\n",
            static_cast<unsigned long long>(TagSeq(data)),
            static_cast<unsigned long long>(TagIndex(data)),
            static_cast<unsigned long long>(seq));
        std::abort();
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
