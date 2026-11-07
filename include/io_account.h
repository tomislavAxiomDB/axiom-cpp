#pragma once

// ─── AXIOM_INSTRUMENT: compile out ALL hot-path measurement ───
//
// Instrumentation on a hot path is a confound, not just an overhead. Measured:
// per-Put diagnostic counters and a hash for a disabled filter cost ~10% of churn
// throughput (54.051s -> 47.831s when removed, 22e3362), which is more than most
// of the real optimisations gained. What remains is ~19 shared-cache-line atomic
// RMWs and ~6 clock_gettime calls PER GET (four get_segs_ StallSite::Record calls
// at 3-4 RMWs each, plus IoScope's five).
//
// Build with -DAXIOM_INSTRUMENT=0 to compile every scope and counter to nothing,
// so any change can be measured with and without measurement and the two compared.
// Default 1: the diagnostics are how this project finds anything.
#ifndef AXIOM_INSTRUMENT
#define AXIOM_INSTRUMENT 1
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <unistd.h>
#include <sys/resource.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <ostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include "pressure_io_gate.h"

namespace axiom {

// ─── IoAccount: per-class device IO accounting, in-process and attributable ───
//
// WHY. External iostat gave us the operating point but cannot attribute it. It
// showed that this device has a good point we touch and lose: 400 MiB/s read
// PLUS 390 MiB/s write at queue depth ~40 with 1.2-3.3ms reads (s23-s25 of the
// paced run), versus 400 read but only 287 write at depth 145 with 20-30ms reads
// (s20-s22) -- deeper queue was worse on BOTH axes -- versus 275-500 MB/s
// combined at depth 6-9 when no merge was running. Holding the good point is the
// remaining ~2x, and it cannot be steered from a number that lumps point lookups
// in with merge input and flush output.
//
// CONCURRENCY WITHOUT A SAMPLER. Each operation adds its own service time to
// busy_ns. Over any interval, average in-flight = Δbusy_ns / Δwall_ns (Little's
// law), which is what iostat calls aqu-sz -- exact rather than sampled, with no
// polling thread, and computable per class. Average latency is Δbusy_ns / Δops
// over the same interval. inflight is kept as a live gauge for the same reason a
// controller wants an instantaneous reading, not just an average.
//
// This header is accounting ONLY. It changes no IO decision, issues nothing,
// blocks nothing, and touches neither the TRLMap nor the tiering structure --
// the byte streams and their order are exactly as before. It exists so the
// adaptive in-flight bound that comes next has a signal to close a loop on, and
// so its effect can be judged per class instead of inferred.
//
// COST. Two steady_clock reads and three relaxed atomic adds per operation. At
// 50k gets/s that is ~100k clock reads/s against operations that each cost tens
// of microseconds of device time; compaction issues 1MB units, so a few thousand
// per second. Counters are per class and cache-line padded, so the write-side
// classes do not ping-pong with the read-side ones.
class IoAccount {
public:
    enum Class : int {
        kGetRead = 0,     // foreground point-lookup pread: the latency that matters
        kCompactRead,     // merge input chunks
        kCompactWrite,    // merge output pages
        kFlushWrite,      // memtable flush output pages
        kWalWrite,        // WAL append
        kWalFsync,        // WAL durability barrier
        kScanRead,        // range-scan page waves (one wave = N device reads)
        kNumClasses
    };

    struct Counters {
        std::atomic<uint64_t> ops{0};
        std::atomic<uint64_t> bytes{0};
        std::atomic<uint64_t> busy_ns{0};      // summed service time; /Δwall = concurrency
        std::atomic<int64_t> inflight{0};      // live gauge
        // Pad to keep classes off each other's cache lines: the flush threads and
        // the get threads hit different classes concurrently and constantly.
        char pad[64 - ((4 * sizeof(std::atomic<uint64_t>)) % 64)];
    };

    static IoAccount& Instance() {
        static IoAccount inst;
        return inst;
    }

    Counters& operator[](Class c) { return c_[static_cast<int>(c)]; }
    const Counters& operator[](Class c) const { return c_[static_cast<int>(c)]; }

    // A point-in-time copy, for differencing two snapshots over an interval.
    struct Sample {
        uint64_t ops[kNumClasses];
        uint64_t bytes[kNumClasses];
        uint64_t busy_ns[kNumClasses];
        int64_t inflight[kNumClasses];
        uint64_t wall_ns;
    };

    Sample Snapshot() const {
        Sample s{};
        for (int i = 0; i < kNumClasses; ++i) {
            s.ops[i] = c_[i].ops.load(std::memory_order_relaxed);
            s.bytes[i] = c_[i].bytes.load(std::memory_order_relaxed);
            s.busy_ns[i] = c_[i].busy_ns.load(std::memory_order_relaxed);
            s.inflight[i] = c_[i].inflight.load(std::memory_order_relaxed);
        }
        s.wall_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        return s;
    }

    // Per-class rates between two snapshots. Concurrency is the aqu-sz analogue.
    struct Rate {
        double mib_per_s;
        double ops_per_s;
        double concurrency;   // Δbusy_ns / Δwall_ns
        double avg_lat_us;    // Δbusy_ns / Δops
    };

    static Rate RateBetween(const Sample& a, const Sample& b, Class c) {
        const int i = static_cast<int>(c);
        Rate r{0, 0, 0, 0};
        if (b.wall_ns <= a.wall_ns) return r;
        const double dwall = static_cast<double>(b.wall_ns - a.wall_ns);
        const double dops = static_cast<double>(b.ops[i] - a.ops[i]);
        const double dbytes = static_cast<double>(b.bytes[i] - a.bytes[i]);
        const double dbusy = static_cast<double>(b.busy_ns[i] - a.busy_ns[i]);
        r.mib_per_s = dbytes / (dwall / 1e9) / (1024.0 * 1024.0);
        r.ops_per_s = dops / (dwall / 1e9);
        r.concurrency = dbusy / dwall;
        r.avg_lat_us = dops > 0 ? (dbusy / dops) / 1000.0 : 0.0;
        return r;
    }

    // ─── Foreground read latency AS A FUNCTION of compaction-read pressure ───
    //
    // WHY THIS AND NOT TIME BINS. Binning windows into "merge" vs "non-merge" by
    // wall clock infers a state we can measure directly, and it lies at the edges.
    // Measured 2026-07-31 with 1s windows: merges run 5.6-14.0s so only the first
    // and last window of each is mixed, but those windows are visibly intermediate
    // (cmp-rd = 28, 66, 88, 229 MiB/s where a pure window reads 0 or 350-397), and
    // they pull BOTH bin means toward each other. Worse, the binary label collapses
    // two genuinely different regimes: one merge starves Gets to 10-26k r/s, two
    // OVERLAPPING merges to 644-2,682 r/s -- another 10x, and it is the rarer state
    // that owns the floor.
    //
    // So bucket each foreground read by the compaction-read concurrency in flight
    // when it was ISSUED. That yields a slope instead of a contrast between
    // arbitrary bins, needs no window alignment at all, and cannot be blended by a
    // boundary. inflight is already maintained as a live gauge, so sampling it is
    // one relaxed load.
    //
    // The bucket index IS the concurrent compaction-read count (saturating at the
    // top bucket). With the compaction read unit fixed by AXIOM_CMP_READ_PAGES
    // (default 256 pages = 1 MiB), count is proportional to bytes queued ahead,
    // which is the quantity that sets head-of-line delay.
    // A MAX cannot answer the question a tail poses. q0 max came back at 80-89ms with
    // ZERO compaction reads in flight, and a single maximum cannot distinguish a
    // one-in-a-million device event from a systematic stall -- fio reports p99.9 of
    // 440-561us for this read shape but no max at all, so it does not bound ours
    // either. So keep a log2 latency histogram per pressure bucket and report real
    // percentiles. 9 x 40 x 8B = 2.9 KiB total, fixed: nothing here scales with the
    // number of items in the database.
    static constexpr int kCmpBuckets = 9;   // 0,1,2,...,7, 8+
    static constexpr int kLatBins = 40;     // log2(ns): bin i covers [2^i, 2^(i+1))
    struct CmpPressureHist {
        std::atomic<uint64_t> n[kCmpBuckets];
        std::atomic<uint64_t> ns[kCmpBuckets];
        std::atomic<uint64_t> max_ns[kCmpBuckets];
        std::atomic<uint64_t> lat[kCmpBuckets][kLatBins];
    };
    static int LatBin(uint64_t ns) {
        const int b = 63 - __builtin_clzll(ns | 1);
        return b < 0 ? 0 : (b >= kLatBins ? kLatBins - 1 : b);
    }
    // Percentile from the log2 histogram, reported as the UPPER edge of the bin the
    // percentile falls in. Resolution is a factor of 2, which is ample for telling
    // 500us from 80ms and is stated rather than implied.
    static uint64_t PercentileNs(const uint64_t* bins, uint64_t total, double p) {
        if (total == 0) return 0;
        const uint64_t want = static_cast<uint64_t>(p * static_cast<double>(total));
        uint64_t seen = 0;
        for (int i = 0; i < kLatBins; ++i) {
            seen += bins[i];
            if (seen >= want) return 1ull << (i + 1);
        }
        return 1ull << kLatBins;
    }
    CmpPressureHist& GetVsCmpRead() { return get_vs_cmp_; }
    const CmpPressureHist& GetVsCmpRead() const { return get_vs_cmp_; }

    // ─── The q0 RESIDUAL: why is a read slow with NO compaction read in flight? ──
    //
    // Measured 2026-07-31, and this is the open question the cap does not touch:
    //                        p99        p99.9
    //   device idle          207.9us    725.0us
    //   device + 300MB/s wr  257.0us    561.2us
    //   ours at q0          4194.3us   8388.6us     <- 16x and 12-15x worse
    // The device's own tail does not begin until p99.99 (19.8ms) so it cannot explain
    // a p99 of 4.2ms. Something of OURS is stalling ~1% of uncontended reads.
    //
    // Rather than argue between candidates (our own writes / rw_lock_ 15.8ms max /
    // fqmx 82ms tail / writeback bursts), classify the read by the WRITE depth in
    // flight when it was issued -- same trick that turned the merge-vs-non-merge
    // argument into a slope. Recorded ONLY for reads at compaction-read depth 0, so
    // it isolates precisely the residual and costs the other ~4% of reads nothing.
    //
    // Write depth = kCompactWrite + kFlushWrite + kWalWrite in flight: three relaxed
    // loads, and only on the q0 path.
    CmpPressureHist& Q0ByWriteDepth() { return q0_by_wr_; }
    const CmpPressureHist& Q0ByWriteDepth() const { return q0_by_wr_; }

    // ─── CONTROL: is the "device time" tail actually SCHEDULING DELAY? ───────────
    //
    // Every latency in this header is measured as t0=now(); op(); now()-t0. With
    // 20+ threads on 8 cores, a thread returning from pread must be RESCHEDULED
    // before it can execute the second clock read -- so a preemption in that gap is
    // recorded as device time. That would explain a tail that is flat across every
    // IO depth (measured 2026-07-31: q0 p99 = 4194.3us at write depth 0, 1, 2 AND 3,
    // with the device itself at p99 207.9us idle / 257.0us under 300MB/s writes).
    //
    // So take the SAME measurement with NO operation in between: two adjacent clock
    // reads. Anything above a few hundred ns is the measurement apparatus, not IO.
    // If this histogram's p99 is milliseconds, every tail number here is
    // contaminated and the q0 residual is scheduling, not the device.
    // Bucket 0 only; the shape is what matters.
    CmpPressureHist& ClockPairControl() { return clockpair_; }
    const CmpPressureHist& ClockPairControl() const { return clockpair_; }

    // ─── Pressure sampled at COMPLETION, not just at issue ──────────────────────
    //
    // The issue-time bucket has a blind spot that inflates exactly the q0 tail. A
    // compaction read takes ~2.5ms; a foreground read takes ~65us. A foreground read
    // submitted during a gap can be OVERTAKEN -- compaction submits a 1 MiB read
    // microseconds later and the device is free to serve it first -- so that read is
    // filed under q0 while actually serving its whole life under full compaction
    // pressure. That would raise the q0 p99 while leaving the q0 median clean, and
    // would look flat against write depth. Which is precisely what we measured:
    // q0 p50 131.1us (healthy, matches the device) but p99 4194.3us against a device
    // p99 of 255-309us measured under writes, 16x footprint, and metadata churn.
    //
    // So also bucket by max(depth at issue, depth at completion). If the tail moves
    // out of bucket 0 under this classification, the "q0 residual" was an artifact
    // of when the covariate was sampled -- not a device stall and not our code.
    CmpPressureHist& ByMaxCmpDepth() { return by_max_cmp_; }
    const CmpPressureHist& ByMaxCmpDepth() const { return by_max_cmp_; }

    // ─── Was this read PREEMPTED? Ask the kernel, do not infer. ──────────────────
    //
    // The clock-pair control (two adjacent now() calls) proved the clock reads are
    // honest, but it spans ~20ns -- it cannot bound preemption during a 65us syscall,
    // which is ~3000x longer. So sample ru_nivcsw (involuntary context switches) from
    // getrusage(RUSAGE_THREAD) around the pread: a nonzero delta means THIS read was
    // descheduled while in flight, and the wall time we recorded includes runqueue
    // wait rather than device service.
    //
    // Bucket 0 = no involuntary switch, bucket 1 = one or more. If bucket 0's p99 is
    // device-like (255-309us measured by fio under writes, 16x footprint, and
    // metadata churn) while bucket 1 owns the 4194us tail, then the q0 residual is
    // scheduling and eight other hypotheses died for nothing.
    //
    // getrusage is a syscall, so this is SAMPLED 1-in-64 (still ~30k samples/run).
    // Sampling is by a thread-local counter: no shared state, no atomics on the path.
    CmpPressureHist& ByPreemption() { return by_preempt_; }
    const CmpPressureHist& ByPreemption() const { return by_preempt_; }

    struct HistSample {
        uint64_t n[kCmpBuckets];
        uint64_t ns[kCmpBuckets];
        uint64_t max_ns[kCmpBuckets];
    };
    HistSample HistSnapshot() const {
        HistSample s{};
        for (int i = 0; i < kCmpBuckets; ++i) {
            s.n[i] = get_vs_cmp_.n[i].load(std::memory_order_relaxed);
            s.ns[i] = get_vs_cmp_.ns[i].load(std::memory_order_relaxed);
            s.max_ns[i] = get_vs_cmp_.max_ns[i].load(std::memory_order_relaxed);
        }
        return s;
    }

    // Whole-run percentile table, one line per pressure bucket. Printed once at the
    // end of churn: percentiles are not meaningful per 1s window at these counts, and
    // the point is the SHAPE of the tail, not its evolution.
    void DumpCmpPressurePercentiles(std::ostream& os) const {
        DumpHist(os, get_vs_cmp_,
                 "  getrd-vs-cmpq percentiles (foreground read latency by "
                 "compaction-read depth at issue)\n");
        DumpHist(os, q0_by_wr_,
                 "  q0-by-WRITE-depth percentiles (reads with NO compaction read in "
                 "flight, bucketed by cmp-wr+flu-wr+wal-wr in flight)\n");
        DumpHist(os, by_preempt_,
                 "  by-PREEMPTION (0 = no involuntary ctx switch during the read, "
                 "1 = preempted; sampled 1-in-64 via getrusage RUSAGE_THREAD)\n");
        DumpHist(os, by_max_cmp_,
                 "  by-MAX-cmp-depth percentiles (max of compaction-read depth at "
                 "issue AND at completion -- catches reads that were overtaken)\n");
        DumpHist(os, clockpair_,
                 "  CONTROL: two adjacent clock reads, NO io between (anything above "
                 "sub-us is scheduling delay, not device)\n");
    }
    void DumpHist(std::ostream& os, const CmpPressureHist& h,
                  const char* header) const {
        os << header;
        os << "    q      reads      mean       p50       p90       p99     p99.9"
              "       max\n";
        for (int b = 0; b < kCmpBuckets; ++b) {
            const uint64_t n = h.n[b].load(std::memory_order_relaxed);
            if (n == 0) continue;
            uint64_t bins[kLatBins];
            for (int i = 0; i < kLatBins; ++i)
                bins[i] = h.lat[b][i].load(std::memory_order_relaxed);
            const uint64_t sum = h.ns[b].load(std::memory_order_relaxed);
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "   %2d%s %10llu %9.1f %9.1f %9.1f %9.1f %9.1f %9.1f\n",
                          b, (b == kCmpBuckets - 1 ? "+" : " "),
                          (unsigned long long)n,
                          (double)sum / (double)n / 1000.0,
                          PercentileNs(bins, n, 0.50) / 1000.0,
                          PercentileNs(bins, n, 0.90) / 1000.0,
                          PercentileNs(bins, n, 0.99) / 1000.0,
                          PercentileNs(bins, n, 0.999) / 1000.0,
                          (double)h.max_ns[b].load(std::memory_order_relaxed)
                              / 1000.0);
            os << buf;
        }
    }

    static const char* Name(Class c) {
        switch (c) {
            case kGetRead: return "get-rd";
            case kCompactRead: return "cmp-rd";
            case kCompactWrite: return "cmp-wr";
            case kFlushWrite: return "flu-wr";
            case kWalWrite: return "wal-wr";
            case kWalFsync: return "wal-fsync";
            case kScanRead: return "scan-rd";
            default: return "?";
        }
    }

private:
    IoAccount() {
        for (int i = 0; i < kCmpBuckets; ++i) {
            get_vs_cmp_.n[i].store(0, std::memory_order_relaxed);
            get_vs_cmp_.ns[i].store(0, std::memory_order_relaxed);
            get_vs_cmp_.max_ns[i].store(0, std::memory_order_relaxed);
            by_preempt_.n[i].store(0, std::memory_order_relaxed);
            by_preempt_.ns[i].store(0, std::memory_order_relaxed);
            by_preempt_.max_ns[i].store(0, std::memory_order_relaxed);
            for (int j = 0; j < kLatBins; ++j)
                by_preempt_.lat[i][j].store(0, std::memory_order_relaxed);
            by_max_cmp_.n[i].store(0, std::memory_order_relaxed);
            by_max_cmp_.ns[i].store(0, std::memory_order_relaxed);
            by_max_cmp_.max_ns[i].store(0, std::memory_order_relaxed);
            for (int j = 0; j < kLatBins; ++j)
                by_max_cmp_.lat[i][j].store(0, std::memory_order_relaxed);
            clockpair_.n[i].store(0, std::memory_order_relaxed);
            clockpair_.ns[i].store(0, std::memory_order_relaxed);
            clockpair_.max_ns[i].store(0, std::memory_order_relaxed);
            for (int j = 0; j < kLatBins; ++j)
                clockpair_.lat[i][j].store(0, std::memory_order_relaxed);
            q0_by_wr_.n[i].store(0, std::memory_order_relaxed);
            q0_by_wr_.ns[i].store(0, std::memory_order_relaxed);
            q0_by_wr_.max_ns[i].store(0, std::memory_order_relaxed);
            for (int j = 0; j < kLatBins; ++j) {
                get_vs_cmp_.lat[i][j].store(0, std::memory_order_relaxed);
                q0_by_wr_.lat[i][j].store(0, std::memory_order_relaxed);
            }
        }
    }
    Counters c_[kNumClasses];
    CmpPressureHist get_vs_cmp_;
    CmpPressureHist q0_by_wr_;
    CmpPressureHist clockpair_;
    CmpPressureHist by_max_cmp_;
    CmpPressureHist by_preempt_;
};

// ─── IoScheduler: pressure-balanced I/O issuance ───
//
// Every primary device operation enters this scheduler. Admission may block,
// but there is no rejection or drop path. Production learns one shared device
// issue depth from measured completion-rate curves; CPU execution capacity is
// deliberately absent because a blocked syscall does not consume a CPU core.
//
// PRESSURE, NOT PRESETS.  Each class's pressure is exactly the number of its
// operations waiting to issue.  There are no workload modes, pipeline-specific
// weights, request rejection paths, workload-supplied queue-depth controls, or
// private per-class concurrency ceilings.
//
// DEPTH. The controller measures 4 KiB-equivalent aggregate service rate at the
// current depth, probes a geometrically deeper depth, and keeps it only when the
// device completes more work per unit time. A rejected interval is bisected and
// the adjacent depth is revisited indefinitely, so the result is learned rather
// than supplied by the workload or machine topology. The limit has no static
// maximum: queued demand is its natural bound.
//
// CLAIM, DO NOT RESERVE. A returned slot is not charged to a condition-variable
// waiter. The waiter (or a newly arriving runnable thread of the selected class)
// claims it only after running under the scheduler mutex. Thus `inflight` denotes
// a thread about to enter its syscall, never capacity stranded on a sleeping
// thread. This distinction is load-bearing above the learned depth.
//
// BALANCE. Dynamic weighted virtual time gives capacity in proportion to current
// queue depth. Reads and writes use the same rule: a deeper queue receives a
// larger share of the next claims. A newly active class joins the minimum active
// virtual time rather than inheriting stale scheduling debt. Ordering within an
// I/O class is owned by its caller (for example the WAL mutex), not by admission.
//
// DEADLOCK.  IoScope wraps exactly one syscall and no scheduled I/O is nested.
// A waiter may retain an FD pin or a WAL mutex, but an already-issued syscall needs
// neither to complete and return its slot.  At least one slot always exists.
//
// This is deliberately outside AXIOM_INSTRUMENT: scheduling is product behavior,
// not a diagnostic side effect.
class IoScheduler {
public:
    struct Ticket {
        IoAccount::Class io_class = IoAccount::kGetRead;
        uint64_t requested_units = 1;
        uint64_t queued_ns = 0;
        uint32_t issue_depth = 0;
        uint32_t depth_weight = 1;   // device requests this ticket occupies
        uint64_t pressure_units = 1;
        uint64_t pressure_order = 0;
        bool valid = false;
        // latency engine
        bool foreground = false;         // never admitted
        bool steers = false;             // feeds the latency controller (reads only)
        bool bg_idle_at_issue = false;   // no background units in flight at issue
    };

    // DEPTH UNIT (AXIOM_IO_SCHED_MODE, 2026-09-06).
    //   ops   (default) one admitted operation = one unit of issue depth, the
    //         behaviour every result before this date was measured with.
    //   units one admitted operation occupies as many depth units as DEVICE
    //         REQUESTS it issues. A range-scan wave submits one read per
    //         visible run in a single io_uring_submit, so under `ops` a learned
    //         depth of 12 meant 12 waves = ~100 reads at the drive, a fifth of
    //         what saturates it (measured 10M Workload E: 24,372 tx/s with the
    //         wave admitted as one op, 73,915 with admission bypassed). Under
    //         `units` the controller's depth is in the same currency as the
    //         drive's queue whatever mix of single reads and waves is issued.
    //         An operation wider than the whole limit is still admitted when
    //         nothing is in flight, so progress never depends on the limit.
    //   off   Acquire returns an invalid ticket without taking the mutex; no
    //         admission and no per-class queue statistics. The A/B control.
    //
    // REDESIGN (2026-09-06, docs/io_scheduler_redesign_2026-09-06.md). Both
    // `ops` and `units` are the LEGACY admission engine: one global mutex taken
    // twice per I/O, a condvar sleep when the depth is full, and a controller
    // that learns "productive depth" from aggregate throughput. Measured on one
    // binary, adjacent arms, 10M records, 96 threads: Workload C 251K Gets/s
    // admitted vs 449K with admission off; Workload E 154K tx/s with waves
    // bypassing admission vs 50K (units) / 83K (ops) admitted. The mutex, not
    // the drive, set the pace, and the controller learned that ceiling.
    //
    //   latency  (default) FOREGROUND NEVER WAITS, BACKGROUND YIELDS. Gets,
    //            scan waves and WAL I/O are never admitted; they are timed. The
    //            background classes (compaction read/write, flush write) share
    //            one budget of 4 KiB units in flight, acquired by CAS and waited
    //            for on a condvar only background threads touch. The budget is
    //            steered by foreground service latency against a baseline
    //            learned from foreground completions issued with no background
    //            in flight: above target it shrinks (never below a floor), below
    //            it grows (never above a cap), and with no foreground traffic it
    //            opens to the cap so idle-time folds run at device speed.
    //            Knobs: AXIOM_IO_BG_LATENCY_FACTOR (1.5), AXIOM_IO_BG_FLOOR_UNITS
    //            (64 = 256 KiB), AXIOM_IO_BG_CAP_UNITS (16384 = 64 MiB).
    //   pressure  READY-REQUEST SELECTION across caller, merge-read, merge-write
    //             and flush pipelines. Fullness and transfer cost order ready
    //             requests. Already submitted operations never hold up their
    //             selection. Existing producer/buffer/ring bounds are retained;
    //             no device-depth estimate, latency target or cap is invented.
    //             Gets/scans share caller pressure, flush pressure is immutable
    //             sets / stop limit, and merge pressure is tier debt or the
    //             scan work removed by an active fold. WAL retains its commit-
    //             path admission exemption. See pressure_io_gate.h.
    enum class Mode : int { kOps = 0, kUnits = 1, kOff = 2, kLatency = 3, kPressure = 4 };
    static Mode ModeFromEnv() {
        const char* e = std::getenv("AXIOM_IO_SCHED_MODE");
        if (e == nullptr || e[0] == '\0') return Mode::kLatency;
        if (std::strncmp(e, "legacy-units", 12) == 0) return Mode::kUnits;
        if (std::strncmp(e, "legacy", 6) == 0) return Mode::kOps;   // legacy, legacy-ops
        if (e[0] == 'l' || e[0] == 'L') return Mode::kLatency;
        if (e[0] == 'u' || e[0] == 'U') return Mode::kUnits;
        if (e[0] == 'o' && (e[1] == 'f' || e[1] == 'F')) return Mode::kOff;
        if (e[0] == 'p' || e[0] == 'P') return Mode::kPressure;
        if (e[0] == 'o' || e[0] == 'O') return Mode::kOps;
        return Mode::kLatency;
    }
    static const char* ModeName(Mode m) {
        switch (m) {
            case Mode::kOps: return "legacy-ops";
            case Mode::kUnits: return "legacy-units";
            case Mode::kOff: return "off";
            case Mode::kLatency: return "latency";
            case Mode::kPressure: return "pressure";
        }
        return "?";
    }
    static bool IsForeground(IoAccount::Class c) {
        return c == IoAccount::kGetRead || c == IoAccount::kScanRead ||
               c == IoAccount::kWalWrite || c == IoAccount::kWalFsync;
    }
    // Only READS steer the background budget. WAL writes are foreground (never
    // admitted) but not a pressure signal: measured 2026-09-06 at 1B, with WAL
    // latency steering, the load took 694 s against 635 s with the scheduler
    // off (+9.4%), merges under the load ran 517 s of body time against 474,
    // and the per-minute rate showed extra dips in the cascade windows. A
    // write-heavy load has no reads, so with reads as the only signal the
    // budget sits at the cap and the load is untouched; the moment reads
    // appear their latency takes over.
    static bool Steers(IoAccount::Class c) {
        return c == IoAccount::kGetRead || c == IoAccount::kScanRead;
    }
    static uint64_t EnvU64(const char* n, uint64_t dflt) {
        const char* e = std::getenv(n);
        if (e == nullptr || e[0] == '\0') return dflt;
        const unsigned long long v = std::strtoull(e, nullptr, 10);
        return v == 0 ? dflt : static_cast<uint64_t>(v);
    }

    struct ClassStats {
        uint64_t queued = 0;
        uint64_t queued_units = 0;
        uint64_t inflight = 0;
        uint64_t inflight_units = 0;
        // All classes draw from one shared issuance pool. This field reports
        // that shared capacity for log-format compatibility; it is not a
        // per-class cap.
        uint32_t productive_depth = 1;
        uint64_t grants = 0;
        uint64_t queue_ns = 0;
        uint64_t service_ns = 0;
        uint64_t service_units = 0;
        uint64_t depth_explorations = 0;
    };

    struct Stats {
        uint32_t slots = 1;
        uint32_t inflight = 0;
        Mode mode = Mode::kOps;
        bool adaptive = false;
        uint32_t productive_depth = 1;
        uint32_t exploration_depth = 0;
        uint64_t depth_explorations = 0;
        uint32_t tier_pressure = 0;
        uint32_t flush_pressure = 0;
        // latency engine
        uint64_t bg_limit_units = 0;
        uint64_t bg_inflight_units = 0;
        uint64_t bg_floor_units = 0;
        uint64_t bg_cap_units = 0;
        uint64_t fg_lat_us = 0;       // last control window's foreground mean
        uint64_t fg_base_us = 0;      // learned no-background baseline
        uint64_t target_us = 0;
        uint64_t ticks = 0;
        uint64_t throttles = 0;       // ticks that shrank the budget
        uint64_t releases = 0;        // ticks that grew it
        uint64_t idle_opens = 0;      // ticks with no foreground traffic
        uint64_t bg_waits = 0;        // background acquisitions that had to wait
        uint64_t bg_wait_ns = 0;
        // pressure engine
        std::array<double, IoAccount::kNumClasses> pr_weight{};      // pipeline fullness
        std::array<uint64_t, IoAccount::kNumClasses> pr_outstanding{};
        std::array<uint64_t, IoAccount::kNumClasses> pr_inflight{};
        std::array<uint64_t, IoAccount::kNumClasses> pr_latency_us{}; // unused by this engine (0)
        std::array<uint64_t, IoAccount::kNumClasses> pr_contended{};
        std::array<uint64_t, IoAccount::kNumClasses> pr_competing{};
        uint64_t pr_steps = 0;                                        // callers inside, last push
        std::array<ClassStats, IoAccount::kNumClasses> classes{};
    };

    // A non-zero fixed depth exists only for deterministic tests. Production's
    // zero-argument singleton starts at one and learns upward without a ceiling.
    // The sample target is injectable so controller tests need not manufacture
    // production-sized windows; it is not exposed through DatabaseConfig.
    // Legacy engines take `fixed_depth` (0 = adaptive). The latency engine
    // takes its floor/cap/factor from the last three parameters; a test can
    // pin them, the singleton reads them from the environment.
    explicit IoScheduler(uint32_t fixed_depth = 0,
                         uint64_t depth_sample_target = 256,
                         Mode mode = Mode::kOps,
                         uint64_t bg_floor_units = 64,
                         uint64_t bg_cap_units = 16384,
                         uint32_t latency_factor_x1000 = 1500)
        : adaptive_(fixed_depth == 0),
          mode_(mode),
          issue_limit_(fixed_depth == 0 ? 1u : std::max(1u, fixed_depth)),
          productive_depth_(issue_limit_),
          depth_sample_target_(std::max<uint64_t>(1, depth_sample_target)),
          bg_floor_(std::max<uint64_t>(1, bg_floor_units)),
          bg_cap_(std::max<uint64_t>(bg_floor_, bg_cap_units)),
          lat_factor_x1000_(std::max<uint32_t>(1000, latency_factor_x1000)),
          bg_limit_(bg_cap_) {
        if (mode_ == Mode::kLatency && fixed_depth != 0)
            bg_limit_.store(std::min<uint64_t>(bg_cap_, std::max<uint64_t>(bg_floor_, fixed_depth)));
    }

    static IoScheduler& Instance() {
        static IoScheduler scheduler(
            0, 256, ModeFromEnv(),
            EnvU64("AXIOM_IO_BG_FLOOR_UNITS", 64),
            EnvU64("AXIOM_IO_BG_CAP_UNITS", 16384),
            static_cast<uint32_t>(EnvU64("AXIOM_IO_BG_LATENCY_FACTOR_X1000", 1500)));
        return scheduler;
    }

    Mode mode() const { return mode_; }

    // ─── latency engine ───
    Ticket AcquireLatency(IoAccount::Class io_class, size_t bytes, uint32_t requests) {
        Ticket t;
        t.io_class = io_class;
        t.requested_units = WorkUnits(bytes);
        t.depth_weight = std::max<uint32_t>(1, requests);
        t.valid = true;
        if (IsForeground(io_class)) {
            t.foreground = true;
            t.steers = Steers(io_class);
            t.bg_idle_at_issue = bg_inflight_.load(std::memory_order_relaxed) == 0;
            lt_class_grants_[io_class].fetch_add(1, std::memory_order_relaxed);
            return t;
        }
        const uint64_t units = t.requested_units;
        const uint64_t arrival_ns = NowNs();
        bool waited = false;
        for (;;) {
            uint64_t cur = bg_inflight_.load(std::memory_order_relaxed);
            const uint64_t limit = bg_limit_.load(std::memory_order_relaxed);
            // A unit wider than the whole budget still issues on an idle
            // background: progress never depends on the budget.
            if (cur == 0 || cur + units <= limit) {
                if (bg_inflight_.compare_exchange_weak(cur, cur + units,
                                                       std::memory_order_acq_rel,
                                                       std::memory_order_relaxed))
                    break;
                continue;
            }
            waited = true;
            std::unique_lock<std::mutex> lk(bg_mu_);
            // Timed: a budget raised from the foreground side is posted with
            // a notify taken without this mutex, so a wakeup could be lost;
            // 1 ms is far below any background operation's service time.
            bg_cv_.wait_for(lk, std::chrono::milliseconds(1));
        }
        if (waited) {
            const uint64_t w = NowNs() - arrival_ns;
            bg_waits_.fetch_add(1, std::memory_order_relaxed);
            bg_wait_ns_.fetch_add(w, std::memory_order_relaxed);
            lt_class_wait_ns_[io_class].fetch_add(w, std::memory_order_relaxed);
        }
        t.queued_ns = waited ? NowNs() - arrival_ns : 0;
        lt_class_grants_[io_class].fetch_add(1, std::memory_order_relaxed);
        lt_class_inflight_[io_class].fetch_add(units, std::memory_order_relaxed);
        return t;
    }

    void CompleteLatency(const Ticket& t, uint64_t service_ns, size_t bytes) {
        const uint64_t units = bytes == 0 ? t.requested_units : WorkUnits(bytes);
        lt_class_service_ns_[t.io_class].fetch_add(service_ns, std::memory_order_relaxed);
        lt_class_units_[t.io_class].fetch_add(std::max<uint64_t>(1, units), std::memory_order_relaxed);
        if (t.foreground) {
            if (!t.steers) return;
            fg_win_ns_.fetch_add(service_ns, std::memory_order_relaxed);
            fg_win_n_.fetch_add(1, std::memory_order_relaxed);
            if (t.bg_idle_at_issue) {
                idle_win_ns_.fetch_add(service_ns, std::memory_order_relaxed);
                idle_win_n_.fetch_add(1, std::memory_order_relaxed);
            }
            if ((fg_completions_.fetch_add(1, std::memory_order_relaxed) & (kTickCompletions - 1)) ==
                kTickCompletions - 1)
                TryTick(false);
            return;
        }
        // Background: return the units, wake waiters, and run the idle tick
        // when the foreground has been silent for a control interval.
        const uint64_t taken = t.requested_units;
        uint64_t cur = bg_inflight_.load(std::memory_order_relaxed);
        for (;;) {
            const uint64_t next = cur >= taken ? cur - taken : 0;
            if (bg_inflight_.compare_exchange_weak(cur, next, std::memory_order_acq_rel,
                                                   std::memory_order_relaxed))
                break;
        }
        lt_class_inflight_[t.io_class].fetch_sub(
            std::min<uint64_t>(taken, lt_class_inflight_[t.io_class].load(std::memory_order_relaxed)),
            std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(bg_mu_);
            bg_cv_.notify_all();
        }
        const uint64_t now = NowNs();
        if (now - last_tick_ns_.load(std::memory_order_relaxed) > kIdleTickNs &&
            fg_win_n_.load(std::memory_order_relaxed) == 0)
            TryTick(true);
    }

    // One controller step. At most one thread runs it at a time (CAS guard);
    // nobody blocks on it. `idle` marks a step triggered by a background
    // completion after a foreground-silent interval.
    void TryTick(bool idle) {
        uint32_t expected = 0;
        if (!tick_lock_.compare_exchange_strong(expected, 1u, std::memory_order_acq_rel))
            return;
        const uint64_t now = NowNs();
        const uint64_t n = fg_win_n_.exchange(0, std::memory_order_relaxed);
        const uint64_t ns = fg_win_ns_.exchange(0, std::memory_order_relaxed);
        const uint64_t in = idle_win_n_.exchange(0, std::memory_order_relaxed);
        const uint64_t ins = idle_win_ns_.exchange(0, std::memory_order_relaxed);
        ticks_.fetch_add(1, std::memory_order_relaxed);
        last_tick_ns_.store(now, std::memory_order_relaxed);
        if (in > 0) {
            const uint64_t mean = ins / in;
            const uint64_t base = fg_base_ns_.load(std::memory_order_relaxed);
            // EWMA 1/8 after seeding; the baseline follows the workload's own
            // read shape (page size, cache hit mix) and the drive's state.
            fg_base_ns_.store(base == 0 ? mean : base - base / 8 + mean / 8,
                              std::memory_order_relaxed);
        }
        const uint64_t base = fg_base_ns_.load(std::memory_order_relaxed);
        const uint64_t limit = bg_limit_.load(std::memory_order_relaxed);
        uint64_t next = limit;
        if (n == 0) {
            // No foreground traffic in the window: open toward the cap.
            if (idle || (now - last_fg_ns_.load(std::memory_order_relaxed)) > kIdleTickNs) {
                next = std::min<uint64_t>(bg_cap_, limit + std::max<uint64_t>(limit / 2, 64));
                idle_opens_.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            last_fg_ns_.store(now, std::memory_order_relaxed);
            const uint64_t mean = ns / n;
            fg_lat_ns_.store(mean, std::memory_order_relaxed);
            if (base != 0) {
                const uint64_t target = base * lat_factor_x1000_ / 1000u;
                if (mean > target) {
                    next = std::max<uint64_t>(bg_floor_, limit - limit / 4);
                    if (next != limit) throttles_.fetch_add(1, std::memory_order_relaxed);
                } else if (mean * 10 < target * 8) {
                    next = std::min<uint64_t>(bg_cap_, limit + std::max<uint64_t>(limit / 8, 64));
                    if (next != limit) releases_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        if (next != limit) {
            bg_limit_.store(next, std::memory_order_relaxed);
            if (next > limit) bg_cv_.notify_all();   // without bg_mu_: waiters use timed waits
        }
        tick_lock_.store(0, std::memory_order_release);
    }


    // ─── pressure engine (see Mode::kPressure) ───
    // One anchored registration per database. Updates touch only that owner's
    // atomics; sampling borrows all live gauges under the registration lock.
    // The scheduler outlives its registrations, and borrowed gauges outlive
    // unregister. Database explicitly unregisters before member destruction.
    class PressurePipeline {
    public:
        PressurePipeline() = default;
        PressurePipeline(const PressurePipeline&) = delete;
        PressurePipeline& operator=(const PressurePipeline&) = delete;
        ~PressurePipeline() {
            if (scheduler_) scheduler_->UnregisterPressurePipeline(*this);
        }
        void SetCallersInside(uint64_t callers) {
            callers_.store(callers, std::memory_order_relaxed);
        }
        void SetFoldRelief(double fraction) {
            fold_relief_.store(std::clamp(fraction, 0.0, 1.0), std::memory_order_relaxed);
        }
        void SetPipelinePressure(uint32_t tier, uint32_t flush) {
            tier_pressure_.store(std::min<uint32_t>(tier, 200), std::memory_order_relaxed);
            flush_pressure_.store(std::min<uint32_t>(flush, 200), std::memory_order_relaxed);
        }
    private:
        friend class IoScheduler;
        friend struct IoSchedulerTestPeer;
        IoScheduler* scheduler_ = nullptr;
        PressurePipeline* next_ = nullptr;
        const std::atomic<size_t>* immutable_sets_ = nullptr;
        const std::atomic<uint32_t>* tier_pct_ = nullptr;
        size_t stop_sets_ = 0;
        std::atomic<uint64_t> callers_{0};
        std::atomic<double> fold_relief_{0};
        std::atomic<uint32_t> tier_pressure_{0}, flush_pressure_{0};
    };
    void RegisterPressurePipeline(PressurePipeline& pipeline,
                                  const std::atomic<size_t>* immutable_sets, size_t stop_sets,
                                  const std::atomic<uint32_t>* tier_pressure_pct) {
        std::lock_guard<std::mutex> lock(pr_registration_mutex_);
        if (pipeline.scheduler_ == this) return;
        if (pipeline.scheduler_)
            throw std::logic_error("pressure pipeline already belongs to another scheduler");
        pipeline.immutable_sets_ = immutable_sets;
        pipeline.stop_sets_ = stop_sets;
        pipeline.tier_pct_ = tier_pressure_pct;
        pipeline.next_ = pr_pipelines_;
        pipeline.scheduler_ = this;
        pr_pipelines_ = &pipeline;
    }
    void UnregisterPressurePipeline(PressurePipeline& pipeline) {
        std::lock_guard<std::mutex> lock(pr_registration_mutex_);
        for (auto** link = &pr_pipelines_; *link; link = &(*link)->next_) {
            if (*link != &pipeline) continue;
            *link = pipeline.next_;
            pipeline.scheduler_ = nullptr;
            pipeline.next_ = nullptr;
            pipeline.immutable_sets_ = nullptr;
            pipeline.tier_pct_ = nullptr;
            return;
        }
    }
    // The issuing owner supplies its immutable backing-device capability.
    // It changes accounting units only, never I/O shape or resource limits.
    static uint64_t TransferUnits(size_t bytes, size_t limit) {
        return limit == 0 || bytes == 0 ? 1 : 1 + (bytes - 1) / limit;
    }

    // How full class c's own pipeline is against its configured capacity.
    long double PressureFullness(size_t c) const {
        return PressureFullness(c, SamplePressurePipeline());
    }

    static PressureIoGate::Pipe PressurePipe(IoAccount::Class c) {
        switch (c) {
            case IoAccount::kGetRead:
            case IoAccount::kScanRead: return PressureIoGate::kCaller;
            case IoAccount::kCompactRead: return PressureIoGate::kMergeRead;
            case IoAccount::kCompactWrite: return PressureIoGate::kMergeWrite;
            case IoAccount::kFlushWrite: return PressureIoGate::kFlush;
            default: return PressureIoGate::kPipes;
        }
    }

    PressureIoGate::Weights PressureWeights() const {
        // One coherent borrowed-gauge sample per contended selection batch.
        // No registration lock survives into gate selection, wakeup, or I/O;
        // the gate's idle/same-pipeline fast paths do not sample weights.
        const auto pipeline = SamplePressurePipeline();
        return {{PressureFullness(IoAccount::kGetRead, pipeline), pipeline.MergeWeight(),
            pipeline.MergeWeight(), pipeline.FlushWeight()}};
    }

    bool PressureNeverWaits(IoAccount::Class c) const {
        return c == IoAccount::kWalWrite || c == IoAccount::kWalFsync ||
               (pr_flush_exempt_ && c == IoAccount::kFlushWrite);
    }

    Ticket AcquirePressure(IoAccount::Class io_class, size_t bytes, uint32_t requests,
                           size_t max_transfer_bytes) {
        Ticket t;
        t.io_class = io_class;
        t.requested_units = WorkUnits(bytes);
        t.depth_weight = std::max<uint32_t>(1, requests);
        t.valid = true;
        t.foreground = IsForeground(io_class);
        const size_t c = static_cast<size_t>(io_class);
        const uint64_t r = std::max<uint64_t>(t.depth_weight, TransferUnits(bytes, max_transfer_bytes));
        t.pressure_units = r;
        const uint64_t arrival_ns = NowNs();
        pr_out_ops_[c].fetch_add(1);
        pr_out_[c].fetch_add(r);
        // WAL writes and fsyncs retain their commit-path admission exemption.
        if (!PressureNeverWaits(io_class)) {
            const auto selected = pr_gate_.Acquire(
                PressurePipe(io_class), r, [this] { return PressureWeights(); },
                [this, c](bool waiting) {
                    if (waiting) pr_waiters_[c].fetch_add(1, std::memory_order_relaxed);
                    else pr_waiters_[c].fetch_sub(1, std::memory_order_relaxed);
                });
            t.pressure_order = selected.order;
            if (selected.contended) {
                t.queued_ns = NowNs() - arrival_ns;
                lt_class_wait_ns_[c].fetch_add(t.queued_ns, std::memory_order_relaxed);
                pr_contended_[c].fetch_add(1, std::memory_order_relaxed);
                if (selected.competing_pipes)
                    pr_competing_[c].fetch_add(1, std::memory_order_relaxed);
            }
        }
        pr_inflight_[c].fetch_add(r);
        lt_class_grants_[c].fetch_add(1, std::memory_order_relaxed);
        lt_class_inflight_[c].fetch_add(t.requested_units, std::memory_order_relaxed);
        return t;
    }

    void CompletePressure(const Ticket& t, uint64_t service_ns, size_t bytes) {
        const size_t c = static_cast<size_t>(t.io_class);
        const uint64_t r = t.pressure_units;
        const uint64_t units = std::max<uint64_t>(1, bytes == 0 ? t.requested_units : WorkUnits(bytes));
        lt_class_service_ns_[c].fetch_add(service_ns, std::memory_order_relaxed);
        lt_class_units_[c].fetch_add(units, std::memory_order_relaxed);
        lt_class_inflight_[c].fetch_sub(
            std::min<uint64_t>(t.requested_units, lt_class_inflight_[c].load(std::memory_order_relaxed)),
            std::memory_order_relaxed);
        pr_inflight_[c].fetch_sub(r);
        pr_out_[c].fetch_sub(r);
        pr_out_ops_[c].fetch_sub(1);
        // Completion returns its exact charge, including short/error results.
        // Ready selection has no dependency on completion and needs no wake.
    }

    // `requests` is the number of device requests the operation will issue
    // (a scan wave: one per visible run). It weights issue depth only under
    // Mode::kUnits; bytes drive the work units and the rate estimate in every
    // mode.
    Ticket Acquire(IoAccount::Class io_class, size_t bytes, uint32_t requests = 1,
                   size_t max_transfer_bytes = 0) {
        const size_t index = static_cast<size_t>(io_class);
        if (index >= classes_.size()) return {};
        if (mode_ == Mode::kOff) return {};
        if (mode_ == Mode::kLatency) return AcquireLatency(io_class, bytes, requests);
        if (mode_ == Mode::kPressure) return AcquirePressure(io_class, bytes, requests, max_transfer_bytes);
        const uint64_t units = WorkUnits(bytes);
        const uint32_t weight = mode_ == Mode::kUnits ? std::max<uint32_t>(1, requests) : 1u;
        const uint64_t arrival_ns = NowNs();

        std::unique_lock<std::mutex> lock(mutex_);
        ClassState& state = classes_[index];
        if (state.waiting == 0 && state.inflight == 0)
            state.virtual_finish = MinimumActiveVirtualFinishLocked();
        ++state.waiting;
        state.waiting_units += units;
        for (;;) {
            const ClassChoice choice = BestClassLocked();
            // An operation wider than the whole limit is admitted when the
            // device is idle: at least one operation can always issue.
            const bool fits = total_inflight_ == 0 ||
                              total_inflight_ + weight <= issue_limit_;
            if (fits && choice.index == index) {
                if (state.waiting == 0 || state.waiting_units < units)
                    std::abort();
                --state.waiting;
                state.waiting_units -= units;
                state.virtual_finish = choice.finish;
                ++state.inflight;
                state.inflight_units += units;
                ++state.grants;
                total_inflight_ += weight;
                ++total_grants_;

                const uint64_t claim_ns = NowNs();
                const uint64_t queued_ns = claim_ns - arrival_ns;
                state.queue_ns += queued_ns;
                virtual_floor_ = MinimumActiveVirtualFinishLocked();
                NotifyAdmissibleLocked();

                Ticket ticket;
                ticket.io_class = io_class;
                ticket.requested_units = units;
                ticket.queued_ns = queued_ns;
                ticket.issue_depth = total_inflight_;
                ticket.depth_weight = weight;
                ticket.valid = true;
                return ticket;
            }
            state.admissible.wait(lock);
        }
    }

    void Complete(const Ticket& ticket, uint64_t service_ns, size_t bytes) {
        if (!ticket.valid) return;
        if (mode_ == Mode::kLatency) { CompleteLatency(ticket, service_ns, bytes); return; }
        if (mode_ == Mode::kPressure) { CompletePressure(ticket, service_ns, bytes); return; }
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t index = static_cast<size_t>(ticket.io_class);
        if (index >= classes_.size()) return;
        ClassState& state = classes_[index];
        const uint64_t units = bytes == 0 ? ticket.requested_units
                                          : WorkUnits(bytes);
        state.service_ns += service_ns;
        state.service_units += std::max<uint64_t>(1, units);
        UpdateDepthControllerLocked(ticket.issue_depth, ticket.depth_weight,
                                    service_ns, std::max<uint64_t>(1, units));

        if (state.inflight > 0) --state.inflight;
        if (state.inflight_units >= ticket.requested_units)
            state.inflight_units -= ticket.requested_units;
        else
            state.inflight_units = 0;
        total_inflight_ = total_inflight_ >= ticket.depth_weight
            ? total_inflight_ - ticket.depth_weight : 0u;
        NotifyAdmissibleLocked();
    }

    // Retain pipeline pressure as telemetry. It deliberately has no effect on
    // dispatch: outstanding I/O operations are the scheduler's only demand
    // signal, so storage geometry cannot silently become a scheduling policy.
    Stats GetStats() const {
        const auto pipeline = SamplePressurePipeline();
        if (mode_ == Mode::kPressure) {
            Stats st;
            st.mode = mode_;
            st.adaptive = true;
            uint64_t inflight = 0;
            for (size_t i = 0; i < IoAccount::kNumClasses; ++i) {
                if (i == IoAccount::kFlushWrite)
                    st.pr_weight[i] = static_cast<double>(pipeline.FlushWeight());
                else if (i == IoAccount::kCompactRead || i == IoAccount::kCompactWrite)
                    st.pr_weight[i] = static_cast<double>(pipeline.MergeWeight());
                else st.pr_weight[i] = static_cast<double>(PressureFullness(i, pipeline));
                st.pr_outstanding[i] = pr_out_[i].load(std::memory_order_relaxed);
                st.pr_inflight[i] = pr_inflight_[i].load(std::memory_order_relaxed);
                st.pr_latency_us[i] = 0;
                st.pr_contended[i] = pr_contended_[i].load(std::memory_order_relaxed);
                st.pr_competing[i] = pr_competing_[i].load(std::memory_order_relaxed);
                inflight += st.pr_inflight[i];
                ClassStats& c = st.classes[i];
                c.grants = lt_class_grants_[i].load(std::memory_order_relaxed);
                c.queue_ns = lt_class_wait_ns_[i].load(std::memory_order_relaxed);
                c.service_ns = lt_class_service_ns_[i].load(std::memory_order_relaxed);
                c.service_units = lt_class_units_[i].load(std::memory_order_relaxed);
                c.inflight = st.pr_inflight[i];
                // Count actual admission waiters. Outstanding minus admitted
                // also includes a caller between announcement and its first
                // eligibility check, which is not evidence of blocking.
                c.queued = pr_waiters_[i].load(std::memory_order_relaxed);
            }
            st.pr_steps = pipeline.callers;
            st.inflight = static_cast<uint32_t>(std::min<uint64_t>(inflight, UINT32_MAX));
            st.slots = st.inflight;
            st.tier_pressure = pipeline.tier_pressure;
            st.flush_pressure = pipeline.flush_pressure;
            return st;
        }
        if (mode_ == Mode::kLatency) {
            Stats st;
            st.mode = mode_;
            st.adaptive = true;
            st.bg_limit_units = bg_limit_.load(std::memory_order_relaxed);
            st.bg_inflight_units = bg_inflight_.load(std::memory_order_relaxed);
            st.bg_floor_units = bg_floor_;
            st.bg_cap_units = bg_cap_;
            st.slots = static_cast<uint32_t>(std::min<uint64_t>(st.bg_limit_units, UINT32_MAX));
            st.inflight = static_cast<uint32_t>(std::min<uint64_t>(st.bg_inflight_units, UINT32_MAX));
            st.productive_depth = st.slots;
            st.fg_lat_us = fg_lat_ns_.load(std::memory_order_relaxed) / 1000;
            st.fg_base_us = fg_base_ns_.load(std::memory_order_relaxed) / 1000;
            st.target_us = st.fg_base_us * lat_factor_x1000_ / 1000u;
            st.ticks = ticks_.load(std::memory_order_relaxed);
            st.throttles = throttles_.load(std::memory_order_relaxed);
            st.releases = releases_.load(std::memory_order_relaxed);
            st.idle_opens = idle_opens_.load(std::memory_order_relaxed);
            st.bg_waits = bg_waits_.load(std::memory_order_relaxed);
            st.bg_wait_ns = bg_wait_ns_.load(std::memory_order_relaxed);
            st.tier_pressure = pipeline.tier_pressure;
            st.flush_pressure = pipeline.flush_pressure;
            for (size_t i = 0; i < IoAccount::kNumClasses; ++i) {
                ClassStats& c = st.classes[i];
                c.grants = lt_class_grants_[i].load(std::memory_order_relaxed);
                c.queue_ns = lt_class_wait_ns_[i].load(std::memory_order_relaxed);
                c.service_ns = lt_class_service_ns_[i].load(std::memory_order_relaxed);
                c.service_units = lt_class_units_[i].load(std::memory_order_relaxed);
                c.inflight_units = lt_class_inflight_[i].load(std::memory_order_relaxed);
                c.productive_depth = st.slots;
            }
            return st;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        Stats stats;
        stats.slots = issue_limit_;
        stats.inflight = total_inflight_;
        stats.mode = mode_;
        stats.adaptive = adaptive_;
        stats.productive_depth = productive_depth_;
        stats.exploration_depth = exploration_depth_;
        stats.depth_explorations = depth_explorations_;
        stats.tier_pressure = pipeline.tier_pressure;
        stats.flush_pressure = pipeline.flush_pressure;
        for (size_t i = 0; i < classes_.size(); ++i) {
            const ClassState& state = classes_[i];
            stats.classes[i] = {
                state.waiting,
                state.waiting_units, state.inflight, state.inflight_units,
                issue_limit_, state.grants, state.queue_ns,
                state.service_ns, state.service_units, depth_explorations_};
        }
        return stats;
    }

private:
    friend struct IoSchedulerTestPeer;
    struct PressurePipelineSample {
        uint64_t callers = 0;
        size_t immutable_sets = 0, stop_sets = 0;
        uint32_t tier_percent = 0;
        double fold_relief = 0;
        uint32_t tier_pressure = 0, flush_pressure = 0;
        long double FlushWeight() const {
            return stop_sets == 0 ? 0.0L
                : static_cast<long double>(immutable_sets) / stop_sets;
        }
        long double MergeWeight() const {
            return std::max<long double>(tier_percent / 200.0L, fold_relief);
        }
    };
    template<class BeforeRead>
    PressurePipelineSample SamplePressurePipeline(BeforeRead&& before_read) const {
        std::lock_guard<std::mutex> lock(pr_registration_mutex_);
        // The production instantiation is an empty lambda, with no runtime
        // hook/state. A test peer can hold this exact borrowed-read boundary.
        before_read();
        PressurePipelineSample sample;
        for (auto* owner = pr_pipelines_; owner; owner = owner->next_) {
            const uint64_t callers = owner->callers_.load(std::memory_order_relaxed);
            sample.callers += std::min(callers, UINT64_MAX - sample.callers);
            const size_t sets = owner->immutable_sets_
                ? owner->immutable_sets_->load(std::memory_order_relaxed) : 0;
            const uint32_t tier = owner->tier_pct_
                ? owner->tier_pct_->load(std::memory_order_relaxed) : 0;
            // Borrow owner storage only while locked; carry numeric values
            // out before normalizing weights. Compare capped fractions exactly
            // so an idle owner's spare capacity cannot dilute a full owner.
            // The common single-owner path needs no fraction comparison.
            const size_t stop = owner->stop_sets_;
            const size_t capped_sets = std::min(sets, stop);
            if (stop != 0 && (sample.stop_sets == 0 ||
                static_cast<unsigned __int128>(capped_sets) * sample.stop_sets >
                    static_cast<unsigned __int128>(sample.immutable_sets) * stop)) {
                sample.immutable_sets = capped_sets;
                sample.stop_sets = stop;
            }
            sample.tier_percent = std::max(sample.tier_percent, std::min<uint32_t>(tier, 200));
            sample.fold_relief = std::max(sample.fold_relief,
                owner->fold_relief_.load(std::memory_order_relaxed));
            sample.tier_pressure = std::max(sample.tier_pressure, owner->tier_pressure_.load(std::memory_order_relaxed));
            sample.flush_pressure = std::max(sample.flush_pressure, owner->flush_pressure_.load(std::memory_order_relaxed));
        }
        return sample;
    }
    PressurePipelineSample SamplePressurePipeline() const {
        return SamplePressurePipeline([] {});
    }
    long double PressureFullness(size_t c, const PressurePipelineSample& pipeline) const {
        switch (static_cast<IoAccount::Class>(c)) {
            case IoAccount::kGetRead:
            case IoAccount::kScanRead: {
                const uint64_t ops = pr_out_ops_[IoAccount::kGetRead].load(std::memory_order_relaxed) +
                    pr_out_ops_[IoAccount::kScanRead].load(std::memory_order_relaxed);
                return pipeline.callers == 0 ? 0.0L
                    : std::min<long double>(1.0L, static_cast<long double>(ops) / pipeline.callers);
            }
            case IoAccount::kWalWrite:
            case IoAccount::kWalFsync:
                return pipeline.callers == 0 ? 0.0L : std::min<long double>(1.0L,
                    static_cast<long double>(pr_out_ops_[c].load()) / pipeline.callers);
            case IoAccount::kFlushWrite: return pipeline.FlushWeight();
            case IoAccount::kCompactRead:
            case IoAccount::kCompactWrite: return pipeline.MergeWeight();
            default: return 0.0L;
        }
    }
    struct ClassChoice {
        size_t index = IoAccount::kNumClasses;
        long double finish = std::numeric_limits<long double>::infinity();
    };

    struct ClassState {
        std::condition_variable admissible;
        uint64_t waiting = 0;
        uint64_t waiting_units = 0;
        uint64_t inflight = 0;
        uint64_t inflight_units = 0;
        uint64_t grants = 0;
        uint64_t queue_ns = 0;
        uint64_t service_ns = 0;
        uint64_t service_units = 0;
        long double virtual_finish = 0;
    };

    struct DepthSample {
        uint64_t completions = 0;
        uint64_t units = 0;
        uint64_t depth_sum = 0;      // issue depth of each sampled grant
        uint32_t max_weight = 1;     // widest operation completed in the window
        long double service_ns = 0;

        void Reset() {
            completions = 0;
            units = 0;
            depth_sum = 0;
            max_weight = 1;
            service_ns = 0;
        }
    };

    static uint64_t NowNs() {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    static uint64_t WorkUnits(size_t bytes) {
        // A zero-byte durability barrier is still one schedulable operation.
        return std::max<uint64_t>(1, (static_cast<uint64_t>(bytes) + 4095) / 4096);
    }

    long double PressureLocked(size_t index) const {
        const ClassState& state = classes_[index];
        return static_cast<long double>(state.waiting);
    }

    long double MinimumActiveVirtualFinishLocked() const {
        long double minimum = std::numeric_limits<long double>::infinity();
        for (const ClassState& state : classes_) {
            if (state.waiting != 0 || state.inflight != 0)
                minimum = std::min(minimum, state.virtual_finish);
        }
        return std::isfinite(minimum) ? minimum : virtual_floor_;
    }

    ClassChoice BestClassLocked() const {
        ClassChoice best;
        for (size_t i = 0; i < classes_.size(); ++i) {
            const ClassState& state = classes_[i];
            if (state.waiting == 0) continue;
            const long double pressure = PressureLocked(i);
            const long double finish = state.virtual_finish + 1.0L / pressure;
            if (finish < best.finish ||
                (finish == best.finish && i < best.index)) {
                best.index = i;
                best.finish = finish;
            }
        }
        return best;
    }

    uint64_t TotalWaitingLocked() const {
        uint64_t waiting = 0;
        for (const ClassState& state : classes_)
            waiting += state.waiting;
        return waiting;
    }

    void NotifyAdmissibleLocked() {
        if (total_inflight_ >= issue_limit_) return;
        const ClassChoice choice = BestClassLocked();
        if (choice.index < classes_.size())
            classes_[choice.index].admissible.notify_one();
    }

    // Units moved per unit of service time at the concurrency the samples
    // were actually issued at. With unit-weight operations every sample sits
    // exactly at `depth`; with wide operations the queue holds the largest
    // multiple of the width that fits, and charging the nominal limit would
    // credit depth the device never saw.
    static long double AggregateRate(uint32_t depth,
                                     const DepthSample& sample) {
        if (sample.units == 0 || sample.service_ns <= 0) return 0;
        const long double measured = sample.completions != 0
            ? static_cast<long double>(sample.depth_sum) / sample.completions
            : static_cast<long double>(depth);
        return measured * sample.units / sample.service_ns;
    }

    void ArmReprobeLocked() {
        const uint64_t interval = depth_sample_target_ >
                std::numeric_limits<uint64_t>::max() / 256u
            ? std::numeric_limits<uint64_t>::max()
            : depth_sample_target_ * 256u;
        next_reprobe_grant_ = total_grants_ >
                std::numeric_limits<uint64_t>::max() - interval
            ? std::numeric_limits<uint64_t>::max()
            : total_grants_ + interval;
    }

    // Smallest limit that admits one more operation of width w than `limit`
    // does now. With w == 1 this is limit + 1.
    static uint32_t NextWiderFitLocked(uint32_t limit, uint32_t w) {
        const uint64_t fits = std::max<uint64_t>(1, limit / w);
        const uint64_t next = (fits + 1) * static_cast<uint64_t>(w);
        return next > std::numeric_limits<uint32_t>::max()
            ? std::numeric_limits<uint32_t>::max()
            : static_cast<uint32_t>(next);
    }

    // Under Mode::kUnits operations are w requests wide, so depths between
    // multiples of w admit no more concurrency than the multiple below them:
    // exploring them one at a time measured a flat rate and stalled the
    // controller at one operation in flight (test_io_scheduler_units). Every
    // candidate depth is therefore pushed to the next width boundary; with
    // w == 1 (every operation before 2026-09-06) the arithmetic is unchanged.
    uint32_t NextExplorationDepthLocked() {
        if (productive_depth_ == std::numeric_limits<uint32_t>::max())
            return 0;
        const uint32_t w = std::max<uint32_t>(1, weight_hint_);
        if (rejected_depth_ > productive_depth_ + 1u) {
            uint32_t mid = productive_depth_ +
                           (rejected_depth_ - productive_depth_) / 2u;
            if (w > 1) mid = (mid / w) * w;
            if (mid > productive_depth_) return mid;
            // Nothing admissible lies between: treat as adjacent and back off.
            rejected_depth_ = productive_depth_ + 1u;
            ArmReprobeLocked();
        }
        if (rejected_depth_ == productive_depth_ + 1u) {
            if (total_grants_ < next_reprobe_grant_) return 0;
            return w > 1 ? NextWiderFitLocked(productive_depth_, w)
                         : rejected_depth_;
        }
        const uint32_t step = std::max<uint32_t>(1, productive_depth_ / 4u);
        uint32_t next = productive_depth_ >
                std::numeric_limits<uint32_t>::max() - step
            ? std::numeric_limits<uint32_t>::max()
            : productive_depth_ + step;
        if (w > 1) next = std::max(next, NextWiderFitLocked(productive_depth_, w));
        return next;
    }

    void MaybeStartDepthExplorationLocked() {
        if (!adaptive_ || exploration_depth_ != 0 ||
            depth_sample_.completions < depth_sample_target_ ||
            TotalWaitingLocked() == 0)
            return;
        weight_hint_ = depth_sample_.max_weight;
        const uint32_t next = NextExplorationDepthLocked();
        if (next == 0 || next <= productive_depth_) return;
        baseline_rate_ = AggregateRate(productive_depth_, depth_sample_);
        if (baseline_rate_ <= 0) return;
        exploration_depth_ = next;
        issue_limit_ = next;
        depth_sample_.Reset();
        ++depth_explorations_;
    }

    void FinishDepthExplorationLocked() {
        if (exploration_depth_ == 0 ||
            depth_sample_.completions < depth_sample_target_)
            return;
        const uint32_t trial = exploration_depth_;
        const long double trial_rate = AggregateRate(trial, depth_sample_);
        // A half-percent margin is larger than timer quantization and avoids
        // paying queueing latency for a statistically flat service curve.
        const bool deeper_is_productive =
            trial_rate > baseline_rate_ * 1.005L;
        exploration_depth_ = 0;
        depth_sample_.Reset();
        if (deeper_is_productive) {
            productive_depth_ = trial;
            issue_limit_ = trial;
            if (rejected_depth_ <= productive_depth_)
                rejected_depth_ = 0;
        } else {
            rejected_depth_ = trial;
            issue_limit_ = productive_depth_;
            if (rejected_depth_ == productive_depth_ + 1u) ArmReprobeLocked();
        }
    }

    void UpdateDepthControllerLocked(uint32_t issue_depth,
                                     uint32_t depth_weight,
                                     uint64_t service_ns,
                                     uint64_t units) {
        if (!adaptive_) return;
        const uint32_t sampled_depth = exploration_depth_ != 0
            ? exploration_depth_ : productive_depth_;
        // A grant is a sample at the sampled depth when the queue was as full
        // as this operation's width allows: it started below the depth and
        // one more operation of the same width would not have fit. With
        // weight 1 this is exactly the old `issue_depth == sampled_depth`.
        // A 6-wide operation under a limit of 7 lands at 6 and is the sample
        // for 7; requiring an exact landing left the controller exploring a
        // depth no grant could reach (found by test_io_scheduler_units).
        depth_sample_.max_weight = std::max(depth_sample_.max_weight, depth_weight);
        const uint32_t before_grant = issue_depth >= depth_weight
            ? issue_depth - depth_weight : 0u;
        const uint64_t next_fit = static_cast<uint64_t>(issue_depth) + depth_weight;
        if (before_grant < sampled_depth && sampled_depth < next_fit &&
            service_ns != 0) {
            ++depth_sample_.completions;
            depth_sample_.units += units;
            depth_sample_.depth_sum += issue_depth;
            depth_sample_.service_ns += service_ns;
        }
        if (exploration_depth_ != 0)
            FinishDepthExplorationLocked();
        else
            MaybeStartDepthExplorationLocked();
    }

    const bool adaptive_;
    const Mode mode_;
    uint32_t issue_limit_ = 1;
    uint32_t productive_depth_ = 1;
    uint32_t exploration_depth_ = 0;
    uint32_t rejected_depth_ = 0;
    uint32_t weight_hint_ = 1;     // widest operation seen in the last sample
    const uint64_t depth_sample_target_;
    uint64_t depth_explorations_ = 0;
    uint64_t total_grants_ = 0;
    uint64_t next_reprobe_grant_ = 0;
    long double baseline_rate_ = 0;
    DepthSample depth_sample_;
    mutable std::mutex mutex_;
    std::array<ClassState, IoAccount::kNumClasses> classes_{};
    uint32_t total_inflight_ = 0;
    long double virtual_floor_ = 0;

    // ─── pressure engine state (fixed size; nothing scales with items) ───
    // A/B switch for the 2026-10-19 evaluation only: flush writes never wait.
    const bool pr_flush_exempt_ = [] {
        const char* e = std::getenv("AXIOM_IO_PRESSURE_FLUSH_EXEMPT");
        return e != nullptr && e[0] == '1';
    }();
    std::atomic<uint64_t> pr_out_[IoAccount::kNumClasses]{};        // outstanding requests
    std::atomic<uint64_t> pr_out_ops_[IoAccount::kNumClasses]{};    // outstanding operations
    std::atomic<uint64_t> pr_inflight_[IoAccount::kNumClasses]{};   // issued requests
    std::atomic<uint32_t> pr_waiters_[IoAccount::kNumClasses]{};
    mutable std::mutex pr_registration_mutex_;
    PressurePipeline* pr_pipelines_ = nullptr;
    PressureIoGate pr_gate_;
    std::array<std::atomic<uint64_t>, IoAccount::kNumClasses> pr_contended_{};
    std::array<std::atomic<uint64_t>, IoAccount::kNumClasses> pr_competing_{};

    // ─── latency engine state (fixed size; nothing scales with items) ───
    static constexpr uint64_t kTickCompletions = 256;      // power of two
    static constexpr uint64_t kIdleTickNs = 20ull * 1000 * 1000;
    const uint64_t bg_floor_ = 64;
    const uint64_t bg_cap_ = 16384;
    const uint32_t lat_factor_x1000_ = 1500;
    std::atomic<uint64_t> bg_limit_{16384};
    std::atomic<uint64_t> bg_inflight_{0};
    std::mutex bg_mu_;                    // background waiters only
    std::condition_variable bg_cv_;
    std::atomic<uint64_t> fg_win_ns_{0}, fg_win_n_{0};
    std::atomic<uint64_t> idle_win_ns_{0}, idle_win_n_{0};
    std::atomic<uint64_t> fg_completions_{0};
    std::atomic<uint64_t> fg_base_ns_{0}, fg_lat_ns_{0};
    std::atomic<uint64_t> last_tick_ns_{0}, last_fg_ns_{0};
    std::atomic<uint32_t> tick_lock_{0};
    std::atomic<uint64_t> ticks_{0}, throttles_{0}, releases_{0}, idle_opens_{0};
    std::atomic<uint64_t> bg_waits_{0}, bg_wait_ns_{0};
    std::atomic<uint64_t> lt_class_grants_[IoAccount::kNumClasses]{};
    std::atomic<uint64_t> lt_class_wait_ns_[IoAccount::kNumClasses]{};
    std::atomic<uint64_t> lt_class_service_ns_[IoAccount::kNumClasses]{};
    std::atomic<uint64_t> lt_class_units_[IoAccount::kNumClasses]{};
    std::atomic<uint64_t> lt_class_inflight_[IoAccount::kNumClasses]{};
};

// RAII around one device operation. Bytes are passed at CONSTRUCTION as the
// amount requested; a short read/write is corrected by Settle() so the accounted
// bytes are the bytes actually moved rather than the bytes hoped for.
class IoScope {
public:
    // Scheduling happens first and outside the instrumentation guard. The device
    // timer starts only after a slot is granted, so busy_ns remains syscall/device
    // service time while scheduler queueing is reported separately.
    IoScope(IoAccount::Class c, size_t bytes, uint32_t requests = 1,
            size_t max_transfer_bytes = 0) {
        policy_bytes_ = bytes;
        scheduler_ticket_ = IoScheduler::Instance().Acquire(c, bytes, requests, max_transfer_bytes);
        policy_t0_ = std::chrono::steady_clock::now();
#if AXIOM_INSTRUMENT
        c_ = c;
        bytes_ = bytes;
        IoAccount::Instance()[c_].inflight.fetch_add(1, std::memory_order_relaxed);
        // Classify a FOREGROUND read by the compaction-read concurrency it is
        // about to compete with. Sampled at issue, not completion: what matters is
        // the queue this request lands behind. One relaxed load; other classes skip
        // it entirely (cbucket_ stays -1 and the dtor does no extra work).
        if (c == IoAccount::kGetRead) {
            const int64_t q = IoAccount::Instance()[IoAccount::kCompactRead]
                                  .inflight.load(std::memory_order_relaxed);
            cbucket_ = q <= 0 ? 0
                     : (q >= IoAccount::kCmpBuckets - 1 ? IoAccount::kCmpBuckets - 1
                                                        : static_cast<int>(q));
            // Only for the uncontended case: which writes were in flight? This is
            // the q0 residual (our p99 4194us vs the device's 208us) and the write
            // classes are the leading suspect.
            if (cbucket_ == 0) {
                IoAccount& a = IoAccount::Instance();
                const int64_t w =
                    a[IoAccount::kCompactWrite].inflight.load(std::memory_order_relaxed) +
                    a[IoAccount::kFlushWrite].inflight.load(std::memory_order_relaxed) +
                    a[IoAccount::kWalWrite].inflight.load(std::memory_order_relaxed) +
                    a[IoAccount::kWalFsync].inflight.load(std::memory_order_relaxed);
                wbucket_ = w <= 0 ? 0
                         : (w >= IoAccount::kCmpBuckets - 1 ? IoAccount::kCmpBuckets - 1
                                                            : static_cast<int>(w));
            }
            // 1-in-64 sample of involuntary context switches across this read, so a
            // preempted read can be told from a slow device. Thread-local counter:
            // no shared state and no atomics on the sampling decision.
            static thread_local uint32_t rusage_tick = 0;
            if ((++rusage_tick & 63u) == 0) {
                struct rusage ru;
                if (getrusage(RUSAGE_THREAD, &ru) == 0) {
                    nivcsw0_ = static_cast<long>(ru.ru_nivcsw);
                    sampled_preempt_ = true;
                }
            }
        }
        t0_ = std::chrono::steady_clock::now();
#else
        (void)bytes;
#endif
    }
    // Record what actually moved. Negative (error) accounts zero bytes but still
    // charges the time, which is correct: a failed read occupied the device.
#if AXIOM_INSTRUMENT
    void Settle(ssize_t moved) {
        bytes_ = moved > 0 ? static_cast<size_t>(moved) : 0;
        policy_bytes_ = bytes_;
    }
    ~IoScope() {
        // Stop the clock BEFORE returning scheduler capacity: dispatch takes a
        // mutex and notifies a waiter, and that cost is ours, not the device's.
        const uint64_t ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0_).count());
        IoAccount::Counters& k = IoAccount::Instance()[c_];
        k.inflight.fetch_sub(1, std::memory_order_relaxed);
        k.ops.fetch_add(1, std::memory_order_relaxed);
        k.bytes.fetch_add(bytes_, std::memory_order_relaxed);
        k.busy_ns.fetch_add(ns, std::memory_order_relaxed);
        // Capture overlap before returning the slot. A newly dispatched merge
        // read begins after this syscall and must not be attributed to it.
        int64_t compact_qend = 0;
        if (cbucket_ >= 0) {
            compact_qend = IoAccount::Instance()[IoAccount::kCompactRead]
                               .inflight.load(std::memory_order_relaxed);
        }
        // Return capacity before the diagnostic histograms below. They describe
        // the completed syscall but are not device work and must not hold a slot.
        IoScheduler::Instance().Complete(scheduler_ticket_, ns, policy_bytes_);
        if (cbucket_ >= 0) {
            // Same read, classified by the WORST pressure it actually saw.
            int ebucket = compact_qend <= 0 ? 0
                        : (compact_qend >= IoAccount::kCmpBuckets - 1
                               ? IoAccount::kCmpBuckets - 1
                               : static_cast<int>(compact_qend));
            if (cbucket_ > ebucket) ebucket = cbucket_;
            IoAccount::CmpPressureHist& m = IoAccount::Instance().ByMaxCmpDepth();
            m.n[ebucket].fetch_add(1, std::memory_order_relaxed);
            m.ns[ebucket].fetch_add(ns, std::memory_order_relaxed);
            m.lat[ebucket][IoAccount::LatBin(ns)].fetch_add(
                1, std::memory_order_relaxed);
            uint64_t mc = m.max_ns[ebucket].load(std::memory_order_relaxed);
            while (ns > mc &&
                   !m.max_ns[ebucket].compare_exchange_weak(
                       mc, ns, std::memory_order_relaxed,
                       std::memory_order_relaxed)) {
            }
            IoAccount::CmpPressureHist& h = IoAccount::Instance().GetVsCmpRead();
            h.n[cbucket_].fetch_add(1, std::memory_order_relaxed);
            h.ns[cbucket_].fetch_add(ns, std::memory_order_relaxed);
            h.lat[cbucket_][IoAccount::LatBin(ns)].fetch_add(
                1, std::memory_order_relaxed);
            // Max is advisory: a relaxed CAS loop, and a lost race only means a
            // slightly low maximum. Never worth blocking a foreground read for.
            uint64_t cur = h.max_ns[cbucket_].load(std::memory_order_relaxed);
            while (ns > cur &&
                   !h.max_ns[cbucket_].compare_exchange_weak(
                       cur, ns, std::memory_order_relaxed, std::memory_order_relaxed)) {
            }
        }
        {
            // The control, taken on the same thread at the same moment as the real
            // measurement, so it sees the identical scheduling conditions.
            const auto ca = std::chrono::steady_clock::now();
            const auto cb = std::chrono::steady_clock::now();
            const uint64_t cns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(cb - ca).count());
            IoAccount::CmpPressureHist& cp = IoAccount::Instance().ClockPairControl();
            cp.n[0].fetch_add(1, std::memory_order_relaxed);
            cp.ns[0].fetch_add(cns, std::memory_order_relaxed);
            cp.lat[0][IoAccount::LatBin(cns)].fetch_add(1, std::memory_order_relaxed);
            uint64_t cc = cp.max_ns[0].load(std::memory_order_relaxed);
            while (cns > cc &&
                   !cp.max_ns[0].compare_exchange_weak(cc, cns,
                       std::memory_order_relaxed, std::memory_order_relaxed)) {
            }
        }
        if (sampled_preempt_) {
            struct rusage ru;
            if (getrusage(RUSAGE_THREAD, &ru) == 0) {
                const int pb = (static_cast<long>(ru.ru_nivcsw) > nivcsw0_) ? 1 : 0;
                IoAccount::CmpPressureHist& pp = IoAccount::Instance().ByPreemption();
                pp.n[pb].fetch_add(1, std::memory_order_relaxed);
                pp.ns[pb].fetch_add(ns, std::memory_order_relaxed);
                pp.lat[pb][IoAccount::LatBin(ns)].fetch_add(
                    1, std::memory_order_relaxed);
                uint64_t pc = pp.max_ns[pb].load(std::memory_order_relaxed);
                while (ns > pc &&
                       !pp.max_ns[pb].compare_exchange_weak(
                           pc, ns, std::memory_order_relaxed,
                           std::memory_order_relaxed)) {
                }
            }
        }
        if (wbucket_ >= 0) {
            IoAccount::CmpPressureHist& w = IoAccount::Instance().Q0ByWriteDepth();
            w.n[wbucket_].fetch_add(1, std::memory_order_relaxed);
            w.ns[wbucket_].fetch_add(ns, std::memory_order_relaxed);
            w.lat[wbucket_][IoAccount::LatBin(ns)].fetch_add(
                1, std::memory_order_relaxed);
            uint64_t wcur = w.max_ns[wbucket_].load(std::memory_order_relaxed);
            while (ns > wcur &&
                   !w.max_ns[wbucket_].compare_exchange_weak(
                       wcur, ns, std::memory_order_relaxed,
                       std::memory_order_relaxed)) {
            }
        }
    }
#else
    void Settle(ssize_t moved) {
        policy_bytes_ = moved > 0 ? static_cast<size_t>(moved) : 0;
    }
    // Scheduling is product behavior, so the uninstrumented build must return its
    // slot and service measurement too.
    ~IoScope() {
        const uint64_t ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - policy_t0_).count());
        IoScheduler::Instance().Complete(scheduler_ticket_, ns, policy_bytes_);
    }
#endif
    IoScope(const IoScope&) = delete;
    IoScope& operator=(const IoScope&) = delete;

private:
    std::chrono::steady_clock::time_point policy_t0_{};
    size_t policy_bytes_ = 0;
    IoScheduler::Ticket scheduler_ticket_{};
#if AXIOM_INSTRUMENT
    IoAccount::Class c_;
    size_t bytes_;
    std::chrono::steady_clock::time_point t0_;
    int cbucket_ = -1;   // >=0 only for kGetRead: compaction-read depth at issue
    int wbucket_ = -1;   // >=0 only for kGetRead AT q0: write depth at issue
    long nivcsw0_ = 0;        // involuntary ctx switches at issue (sampled)
    bool sampled_preempt_ = false;
#endif
};


// ─── CpuAccount: is a background class CPU-bound, IO-bound, or just blocked? ──
//
// WHY. Per-class IO accounting showed flu-wr at qd 0.2-0.4 with healthy per-op
// latency, and get-rd reaching only qd 5.2-5.5 of 8 reader threads. Both are
// consistent with "not waiting on the device" but they do NOT distinguish
// CPU-bound from blocked-on-a-lock-or-a-producer, and those have opposite fixes.
// This closes the accounting: for a class, wall = cpu + io + blocked, and we
// already measure io. Anything left after cpu and io is serialization.
//
// CLOCK_THREAD_CPUTIME_ID is per-thread on-CPU time, so cpu/wall for the worker
// body is the fraction of its life actually executing. Process-wide cores-busy
// comes from /proc/self/stat and answers the separate question of whether the
// BOX is saturated, which is the one thing that would invalidate a serialization
// diagnosis outright.
class CpuAccount {
public:
    enum Class : int { kFlushWork = 0, kCompactWork, kNumCpuClasses };
    struct Counters {
        std::atomic<uint64_t> cpu_ns{0};
        std::atomic<uint64_t> wall_ns{0};
        std::atomic<uint64_t> spans{0};
        char pad[64 - ((3 * sizeof(std::atomic<uint64_t>)) % 64)];
    };
    static CpuAccount& Instance() { static CpuAccount i; return i; }
    Counters& operator[](Class c) { return c_[static_cast<int>(c)]; }
    const Counters& operator[](Class c) const { return c_[static_cast<int>(c)]; }
    static const char* Name(Class c) {
        return c == kFlushWork ? "flush" : (c == kCompactWork ? "cmpct" : "?");
    }
    // Process-wide on-CPU seconds (utime+stime). Difference over an interval,
    // divided by that interval, is cores busy.
    // Process-wide on-CPU seconds (user+sys, all threads). getrusage rather than
    // parsing /proc/self/stat: the comm field can contain spaces and parens, so
    // field-counting there is fragile -- my first attempt silently returned 0.
    // Difference over an interval divided by that interval is CORES BUSY, and
    // that single number decides whether a serialization diagnosis is even
    // admissible: if it approaches the core count, the box is the wall.
    static double ProcCpuSeconds() {
        struct rusage ru;
        if (getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
        return (ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6) +
               (ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6);
    }

private:
    CpuAccount() = default;
    Counters c_[kNumCpuClasses];
};

// RAII around a unit of background work: charges its on-CPU time and its wall
// time to a class, so cpu/wall reveals whether the worker is executing or waiting.
class CpuScope {
public:
#if AXIOM_INSTRUMENT
    explicit CpuScope(CpuAccount::Class c) : c_(c) {
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu0_);
        w0_ = std::chrono::steady_clock::now();
    }
#else
    explicit CpuScope(CpuAccount::Class) {}
#endif
#if AXIOM_INSTRUMENT
    ~CpuScope() {
        struct timespec cpu1;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu1);
        const uint64_t dcpu =
            static_cast<uint64_t>((cpu1.tv_sec - cpu0_.tv_sec) * 1000000000ll +
                                  (cpu1.tv_nsec - cpu0_.tv_nsec));
        const uint64_t dwall = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - w0_).count());
        CpuAccount::Counters& k = CpuAccount::Instance()[c_];
        k.cpu_ns.fetch_add(dcpu, std::memory_order_relaxed);
        k.wall_ns.fetch_add(dwall, std::memory_order_relaxed);
        k.spans.fetch_add(1, std::memory_order_relaxed);
    }
#endif
    CpuScope(const CpuScope&) = delete;
    CpuScope& operator=(const CpuScope&) = delete;
private:
#if AXIOM_INSTRUMENT
    CpuAccount::Class c_;
    struct timespec cpu0_;
    std::chrono::steady_clock::time_point w0_;
#endif
};

// CPU-only accounting for work delegated by an already-accounted CpuScope.
// The parent owns the operation's wall interval; adding that wall time again
// would make parallelism and blocked-time diagnostics mathematically wrong.
class CpuOnlyScope {
public:
#if AXIOM_INSTRUMENT
    explicit CpuOnlyScope(CpuAccount::Class c) : c_(c) {
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu0_);
    }
#else
    explicit CpuOnlyScope(CpuAccount::Class) {}
#endif
#if AXIOM_INSTRUMENT
    ~CpuOnlyScope() {
        struct timespec cpu1;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu1);
        const uint64_t dcpu =
            static_cast<uint64_t>((cpu1.tv_sec - cpu0_.tv_sec) * 1000000000ll +
                                  (cpu1.tv_nsec - cpu0_.tv_nsec));
        CpuAccount::Instance()[c_].cpu_ns.fetch_add(dcpu, std::memory_order_relaxed);
    }
#endif
    CpuOnlyScope(const CpuOnlyScope&) = delete;
    CpuOnlyScope& operator=(const CpuOnlyScope&) = delete;

private:
#if AXIOM_INSTRUMENT
    CpuAccount::Class c_;
    struct timespec cpu0_;
#endif
};

}  // namespace axiom
