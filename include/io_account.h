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
#include <deque>
#include <limits>
#include <mutex>
#include <ostream>
#include <thread>
#include <vector>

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
// Every primary device operation enters this scheduler.  Admission may block,
// but there is no rejection or drop path.  The scheduler owns a fixed number of
// issuance slots derived from the machine's execution capacity and continuously
// divides those slots among point reads, merge reads, merge writes, flush writes,
// WAL writes, and durability barriers.
//
// PRESSURE, NOT PRESETS.  Each class's pressure is its queued service work plus
// the age of its oldest request.  Service cost comes from all completed requests
// in that class, so unlike request sizes are compared in estimated device time.
// The database contributes continuous flush and tier occupancy; those values
// multiply the pressure of work that frees the corresponding bounded resource.
// There are no workload modes, request rejection paths, or workload-supplied
// queue-depth controls.  Each class instead measures its own completion-rate
// curve and revisits the productive concurrency as the device changes.
//
// BALANCE.  Dynamic weighted virtual time gives capacity in proportion to current
// pressure while retaining FIFO order within a class.  Compaction-read pressure
// is the upstream-minus-downstream service-work differential, so the read stage
// feeds output writes at their measured consumption rate instead of creating an
// unproductive device queue.  A newly active class joins the minimum active
// virtual time rather than inheriting stale scheduling debt.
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
        bool valid = false;
    };

    struct ClassStats {
        uint64_t queued = 0;
        uint64_t queued_units = 0;
        uint64_t inflight = 0;
        uint64_t inflight_units = 0;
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
        uint32_t tier_pressure = 0;
        uint32_t flush_pressure = 0;
        std::array<ClassStats, IoAccount::kNumClasses> classes{};
    };

    // Supplying a slot count is used by deterministic tests.  Production uses
    // the machine's execution capacity; this is not a workload-facing knob.
    explicit IoScheduler(uint32_t slots = 0)
        : slots_(slots == 0
              ? std::max(1u, std::thread::hardware_concurrency())
              : std::max(1u, slots)) {
        for (ClassState& state : classes_) {
            state.depth_service_per_unit.resize(slots_ + 1, 0);
            state.depth_samples.resize(slots_ + 1, 0);
            state.next_exploration_grant = kDepthSamples;
            state.exploration_interval = kDepthSamples;
        }
    }

    static IoScheduler& Instance() {
        static IoScheduler scheduler;
        return scheduler;
    }

    Ticket Acquire(IoAccount::Class io_class, size_t bytes) {
        Request request;
        request.io_class = io_class;
        request.units = WorkUnits(bytes);
        request.arrival_ns = NowNs();
        request.sequence = next_sequence_.fetch_add(1, std::memory_order_relaxed);

        std::unique_lock<std::mutex> lock(mutex_);
        ClassState& state = classes_[static_cast<size_t>(io_class)];
        if (state.waiters.empty() && state.inflight == 0)
            state.virtual_finish = MinimumActiveVirtualFinishLocked();
        state.waiters.push_back(&request);
        state.waiting_units += request.units;
        DispatchLocked(request.arrival_ns);
        request.cv.wait(lock, [&request] { return request.granted; });

        Ticket ticket;
        ticket.io_class = io_class;
        ticket.requested_units = request.units;
        ticket.queued_ns = request.grant_ns - request.arrival_ns;
        ticket.issue_depth = request.issue_depth;
        ticket.valid = true;
        return ticket;
    }

    void Complete(const Ticket& ticket, uint64_t service_ns, size_t bytes) {
        if (!ticket.valid) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ClassState& state = classes_[static_cast<size_t>(ticket.io_class)];
        const uint32_t live_depth = static_cast<uint32_t>(
            std::min<uint64_t>(state.inflight, slots_));
        const uint32_t observed_depth =
            std::max(ticket.issue_depth, live_depth);
        if (state.inflight > 0) --state.inflight;
        if (state.inflight_units >= ticket.requested_units)
            state.inflight_units -= ticket.requested_units;
        else
            state.inflight_units = 0;
        if (total_inflight_ > 0) --total_inflight_;

        const uint64_t units = bytes == 0 ? ticket.requested_units
                                          : WorkUnits(bytes);
        state.service_ns += service_ns;
        state.service_units += std::max<uint64_t>(1, units);
        global_service_ns_ += service_ns;
        global_service_units_ += std::max<uint64_t>(1, units);
        if (service_ns != 0 && units != 0) {
            state.depth_service_per_unit[observed_depth] +=
                static_cast<long double>(service_ns) /
                static_cast<long double>(units);
            ++state.depth_samples[observed_depth];
        }
        FinishDepthExplorationLocked(state);
        DispatchLocked(NowNs());
    }

    // Both inputs are continuous 0..200 occupancy signals already maintained by
    // the storage pipeline.  They change relative scheduling weight only; they
    // never enable, disable, accept, or reject an operation.
    void SetPipelinePressure(uint32_t tier_pressure,
                             uint32_t flush_pressure) {
        tier_pressure_.store(std::min<uint32_t>(tier_pressure, 200),
                             std::memory_order_relaxed);
        flush_pressure_.store(std::min<uint32_t>(flush_pressure, 200),
                              std::memory_order_relaxed);
    }

    Stats GetStats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        Stats stats;
        stats.slots = slots_;
        stats.inflight = total_inflight_;
        stats.tier_pressure = tier_pressure_.load(std::memory_order_relaxed);
        stats.flush_pressure = flush_pressure_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < classes_.size(); ++i) {
            const ClassState& state = classes_[i];
            stats.classes[i] = {
                static_cast<uint64_t>(state.waiters.size()),
                state.waiting_units, state.inflight, state.inflight_units,
                state.productive_depth, state.grants, state.queue_ns,
                state.service_ns, state.service_units, state.depth_explorations};
        }
        return stats;
    }

private:
    struct Request {
        IoAccount::Class io_class = IoAccount::kGetRead;
        uint64_t units = 1;
        uint64_t arrival_ns = 0;
        uint64_t grant_ns = 0;
        uint64_t sequence = 0;
        uint32_t issue_depth = 0;
        bool granted = false;
        std::condition_variable cv;
    };

    struct ClassState {
        std::deque<Request*> waiters;
        uint64_t waiting_units = 0;
        uint64_t inflight = 0;
        uint64_t inflight_units = 0;
        uint64_t grants = 0;
        uint64_t queue_ns = 0;
        uint64_t service_ns = 0;
        uint64_t service_units = 0;
        long double virtual_finish = 0;
        uint32_t productive_depth = 1;
        uint32_t exploration_depth = 0;
        uint64_t depth_explorations = 0;
        uint64_t next_exploration_grant = 0;
        uint64_t exploration_interval = 0;
        std::vector<long double> depth_service_per_unit;
        std::vector<uint64_t> depth_samples;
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

    long double EstimatedNsPerUnitLocked(const ClassState& state) const {
        if (state.service_units != 0)
            return static_cast<long double>(state.service_ns) /
                   static_cast<long double>(state.service_units);
        if (global_service_units_ != 0)
            return static_cast<long double>(global_service_ns_) /
                   static_cast<long double>(global_service_units_);
        // Until the first completion, all classes have the same cost per unit;
        // therefore this value affects scale only, never ordering.
        return 1.0L;
    }

    static long double PressureMultiplier(uint32_t pressure) {
        return 1.0L + static_cast<long double>(pressure) / 100.0L;
    }

    long double OutstandingServiceLocked(size_t index) const {
        const ClassState& state = classes_[index];
        return EstimatedNsPerUnitLocked(state) *
               static_cast<long double>(state.waiting_units +
                                        state.inflight_units);
    }

    long double PressureLocked(size_t index, uint64_t now_ns) const {
        const ClassState& state = classes_[index];
        if (state.waiters.empty()) return 0;
        const long double cost = EstimatedNsPerUnitLocked(state);
        const long double queued_service = cost * state.waiting_units;
        const long double age = static_cast<long double>(
            now_ns - state.waiters.front()->arrival_ns);
        const auto io_class = static_cast<IoAccount::Class>(index);
        if (io_class == IoAccount::kFlushWrite) {
            return (queued_service + age) * PressureMultiplier(
                flush_pressure_.load(std::memory_order_relaxed));
        }
        if (io_class == IoAccount::kCompactWrite) {
            return (queued_service + age) * PressureMultiplier(
                tier_pressure_.load(std::memory_order_relaxed));
        }
        if (io_class == IoAccount::kCompactRead) {
            // Compaction is a read -> write pipeline.  Issuing more input reads
            // while output writes are already behind only creates device queue
            // depth; it does not free a tier any sooner.  Use the upstream minus
            // downstream service-work differential, while retaining one head
            // request plus age so reads always make progress.
            const size_t write_index =
                static_cast<size_t>(IoAccount::kCompactWrite);
            const long double downstream =
                OutstandingServiceLocked(write_index);
            const long double head_service =
                cost * state.waiters.front()->units;
            const long double differential = queued_service > downstream
                ? queued_service - downstream : 0.0L;
            const long double pipeline_work =
                std::max(head_service, differential);
            return age + pipeline_work * PressureMultiplier(
                tier_pressure_.load(std::memory_order_relaxed));
        }
        return queued_service + age;
    }

    long double MinimumActiveVirtualFinishLocked() const {
        long double minimum = std::numeric_limits<long double>::infinity();
        for (const ClassState& state : classes_) {
            if (!state.waiters.empty() || state.inflight != 0)
                minimum = std::min(minimum, state.virtual_finish);
        }
        return std::isfinite(minimum) ? minimum : virtual_floor_;
    }

    void MaybeStartDepthExplorationLocked(ClassState& state) {
        if (state.exploration_depth != 0 || state.waiters.empty() ||
            state.productive_depth >= slots_)
            return;
        if (state.grants < state.next_exploration_grant)
            return;
        if (state.depth_samples[state.productive_depth] < kDepthSamples)
            return;
        state.exploration_depth = state.productive_depth + 1;
        state.depth_service_per_unit[state.exploration_depth] = 0;
        state.depth_samples[state.exploration_depth] = 0;
        ++state.depth_explorations;
    }

    void FinishDepthExplorationLocked(ClassState& state) {
        const uint32_t depth = state.exploration_depth;
        if (depth == 0 || state.depth_samples[depth] < kDepthSamples)
            return;
        const uint32_t previous = depth - 1;
        if (state.depth_samples[previous] == 0) return;

        const long double previous_latency =
            state.depth_service_per_unit[previous] /
            state.depth_samples[previous];
        const long double explored_latency =
            state.depth_service_per_unit[depth] /
            state.depth_samples[depth];
        const long double previous_rate = previous / previous_latency;
        const long double explored_rate = depth / explored_latency;
        // Select the measured aggregate-service-rate maximum. Equal service
        // rates choose the shallower depth because it completes each request
        // sooner without reducing throughput.
        const bool deeper_is_faster = explored_rate > previous_rate;
        state.productive_depth = deeper_is_faster ? depth : previous;
        state.exploration_depth = 0;
        if (deeper_is_faster) {
            // Continue learning the service curve while added concurrency is
            // still increasing aggregate completion rate.
            state.exploration_interval = kDepthSamples;
        } else {
            // Revisit a shallower optimum indefinitely, but with geometrically
            // decreasing measurement overhead while the device remains stable.
            state.exploration_interval = state.exploration_interval >
                    std::numeric_limits<uint64_t>::max() / 2
                ? std::numeric_limits<uint64_t>::max()
                : state.exploration_interval * 2;
        }
        state.next_exploration_grant = state.grants >
                std::numeric_limits<uint64_t>::max() -
                    state.exploration_interval
            ? std::numeric_limits<uint64_t>::max()
            : state.grants + state.exploration_interval;
    }

    void DispatchLocked(uint64_t now_ns) {
        while (total_inflight_ < slots_) {
            size_t best = classes_.size();
            long double best_finish = std::numeric_limits<long double>::infinity();
            uint64_t best_sequence = std::numeric_limits<uint64_t>::max();

            for (size_t i = 0; i < classes_.size(); ++i) {
                ClassState& state = classes_[i];
                if (state.waiters.empty()) continue;
                MaybeStartDepthExplorationLocked(state);
                const uint32_t class_limit = state.exploration_depth != 0
                    ? state.exploration_depth : state.productive_depth;
                if (state.inflight >= class_limit) continue;
                Request* head = state.waiters.front();
                const long double pressure = PressureLocked(i, now_ns);
                const long double service =
                    EstimatedNsPerUnitLocked(state) * head->units;
                const long double finish = state.virtual_finish + service / pressure;
                if (finish < best_finish ||
                    (finish == best_finish && head->sequence < best_sequence)) {
                    best = i;
                    best_finish = finish;
                    best_sequence = head->sequence;
                }
            }
            if (best == classes_.size()) break;

            ClassState& state = classes_[best];
            Request* request = state.waiters.front();
            state.waiters.pop_front();
            state.waiting_units -= request->units;
            state.virtual_finish = best_finish;
            ++state.inflight;
            state.inflight_units += request->units;
            ++state.grants;
            ++total_inflight_;

            request->grant_ns = now_ns;
            request->issue_depth = static_cast<uint32_t>(state.inflight);
            request->granted = true;
            state.queue_ns += request->grant_ns - request->arrival_ns;
            request->cv.notify_one();
        }
        virtual_floor_ = MinimumActiveVirtualFinishLocked();
    }

    const uint32_t slots_;
    static constexpr uint64_t kDepthSamples = 32;
    mutable std::mutex mutex_;
    std::array<ClassState, IoAccount::kNumClasses> classes_{};
    uint32_t total_inflight_ = 0;
    long double virtual_floor_ = 0;
    uint64_t global_service_ns_ = 0;
    uint64_t global_service_units_ = 0;
    std::atomic<uint64_t> next_sequence_{0};
    std::atomic<uint32_t> tier_pressure_{0};
    std::atomic<uint32_t> flush_pressure_{0};
};

// RAII around one device operation. Bytes are passed at CONSTRUCTION as the
// amount requested; a short read/write is corrected by Settle() so the accounted
// bytes are the bytes actually moved rather than the bytes hoped for.
class IoScope {
public:
    // Scheduling happens first and outside the instrumentation guard. The device
    // timer starts only after a slot is granted, so busy_ns remains syscall/device
    // service time while scheduler queueing is reported separately.
    IoScope(IoAccount::Class c, size_t bytes) {
        policy_bytes_ = bytes;
        scheduler_ticket_ = IoScheduler::Instance().Acquire(c, bytes);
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
