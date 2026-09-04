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
// FAILURE IS ALWAYS A FALLBACK, NEVER AN ERROR. If the ring cannot be created,
// no SQE is available, or submit fails, this returns a plain pread on the same
// fd/buffer/offset. A missing ring must never turn into a missing key.
#include <liburing.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <unistd.h>

namespace axiom {

class UringRead {
public:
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
    static bool BatchEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("AXIOM_SCAN_URING");
            return !(e && e[0] == '0');
        }();
        return on;
    }
    static void PreadBatch(Request* reqs, size_t n) {
        if (n == 0) return;
        Ring& r = Tl();
        if (!BatchEnabled() || !r.ok) {
            for (size_t i = 0; i < n; ++i)
                reqs[i].result = ::pread(reqs[i].fd, reqs[i].buf, reqs[i].len, reqs[i].off);
            return;
        }
        size_t issued = 0;
        while (issued < n) {
            // One ring-depth group at a time; a scan touching more runs than
            // the depth simply takes several submissions.
            size_t group = 0;
            while (issued + group < n && group < kRingDepth) {
                io_uring_sqe* sqe = io_uring_get_sqe(&r.ring);
                if (sqe == nullptr) break;
                Request& q = reqs[issued + group];
                io_uring_prep_read(sqe, q.fd, q.buf, static_cast<unsigned>(q.len), q.off);
                io_uring_sqe_set_data64(sqe, static_cast<uint64_t>(issued + group));
                ++group;
            }
            if (group == 0) {
                // Ring full or unavailable: finish this one synchronously.
                Request& q = reqs[issued];
                q.result = ::pread(q.fd, q.buf, q.len, q.off);
                ++issued;
                continue;
            }
            const int sub = io_uring_submit(&r.ring);
            if (sub < 0) {
                for (size_t i = 0; i < group; ++i) {
                    Request& q = reqs[issued + i];
                    q.result = ::pread(q.fd, q.buf, q.len, q.off);
                }
                issued += group;
                continue;
            }
            size_t harvested = 0;
            while (harvested < group) {
                io_uring_cqe* cqe = nullptr;
                const int rc = io_uring_wait_cqe(&r.ring, &cqe);
                if (rc < 0 || cqe == nullptr) {
                    // Cannot reissue into buffers that may still be in flight;
                    // report failure for the remainder of this group.
                    for (size_t i = 0; i < group; ++i)
                        if (reqs[issued + i].result == -1 && reqs[issued + i].len != 0)
                            reqs[issued + i].result = -(rc < 0 ? -rc : EIO);
                    break;
                }
                const uint64_t idx = io_uring_cqe_get_data64(cqe);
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

    // pread(2)-identical contract.
    static ssize_t Pread(int fd, void* buf, size_t len, off_t off) {
        Ring& r = Tl();
        if (!r.ok) return ::pread(fd, buf, len, off);

        io_uring_sqe* sqe = io_uring_get_sqe(&r.ring);
        if (sqe == nullptr) return ::pread(fd, buf, len, off);
        io_uring_prep_read(sqe, fd, buf, static_cast<unsigned>(len), off);

        const int sub = io_uring_submit(&r.ring);
        if (sub < 0) return ::pread(fd, buf, len, off);

        io_uring_cqe* cqe = nullptr;
        int rc = Harvest(r, &cqe);
        if (rc < 0 || cqe == nullptr) {
            // Nothing to salvage safely: the SQE may still be in flight against
            // this buffer, so DO NOT reissue into it. Report the error and let
            // the caller's retry ladder re-resolve, exactly as a failed pread.
            errno = -rc;
            return -1;
        }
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
        Ring() {
            unsigned flags = 0;
            if (EnvOn("AXIOM_URING_SQPOLL")) flags |= IORING_SETUP_SQPOLL;
            if (EnvOn("AXIOM_URING_IOPOLL")) flags |= IORING_SETUP_IOPOLL;
            // A synchronous point read has ONE read outstanding; a range scan's
            // first wave has one per visible run. The depth bounds one scan
            // submission, not a pipelining budget across scans.
            if (io_uring_queue_init(kRingDepth, &ring, flags) == 0) ok = true;
        }
        ~Ring() { if (ok) io_uring_queue_exit(&ring); }
        Ring(const Ring&) = delete;
        Ring& operator=(const Ring&) = delete;
    };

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

    // Returns 0 on success (cqe set), or -errno.
    static int Harvest(Ring& r, io_uring_cqe** cqe) {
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
                    return 0;
                struct timespec t1;
                clock_gettime(CLOCK_MONOTONIC, &t1);
                const uint64_t el =
                    static_cast<uint64_t>(t1.tv_sec - t0.tv_sec) * 1000000000ull +
                    static_cast<uint64_t>(t1.tv_nsec - t0.tv_nsec);
                if (el >= budget) break;
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            }
        }
        // Blocking wait: the completion is ours and the thread has nothing else
        // to do, which is precisely the synchronous contract the caller wants.
        return io_uring_wait_cqe(&r.ring, cqe);
    }
};

}  // namespace axiom
