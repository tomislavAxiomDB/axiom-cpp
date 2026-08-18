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

#include <atomic>
#include <cstdio>
#include <ctime>
#include <unistd.h>
#include <sys/resource.h>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <ostream>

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

// ─── IoGate: bound CONCURRENT compaction reads. Not accounting -- policy. ─────
//
// MEASURED BASIS. Two independent measurements, 2026-07-31:
//
// (1) Queue depth buys compaction NOTHING. fio, 1MiB sequential O_DIRECT reads on
//     this device:
//         qd1  399.6 MiB/s   mean lat  2501us   p50  537us
//         qd2  399.7 MiB/s   mean lat  5002us   p50  856us
//         qd4  399.9 MiB/s   mean lat 10002us   p50 1106us
//         qd8  400.2 MiB/s   mean lat 19983us   p50 2474us
//     Bandwidth is flat within 0.15% across an 8x depth range while latency scales
//     exactly linearly -- textbook Little's law with a fixed service rate. The
//     entire queue is deadweight.
//
// (2) That deadweight is what foreground reads wait behind. Bucketing every Get
//     read by the compaction-read depth at ISSUE (getrd-vs-cmpq):
//         q0  155.6us  (95.59% of reads)     q4  4826.2us  31.02x
//         q1 1004.3us   6.46x                q5  6855.3us  44.06x
//         q2 1440.9us   9.26x                q7  9436.7us  60.66x
//         q3 2604.6us  16.74x
//     4.41% of foreground reads face any compaction pressure, and they consume
//     38.9% of all foreground read device time (165.6s of 425.2s).
//
// So capping concurrent compaction reads trades ~0.15% of compaction bandwidth for
// the removal of a queue that costs foreground reads up to 60x. Reads currently at
// q>=2 (54,486 reads, 143.1s) would move to q1 (54.7s): ~21% of all foreground read
// time recovered.
//
// WHY IT CANNOT DEADLOCK. IoScope is RAII around exactly one pread, and no
// compaction read is ever issued while another is held by the same thread (refill
// and prefetch each take the gate, do one pread, release). There is no nesting, so
// no cycle.
//
// WHY IT CANNOT SERIALISE FOREGROUND READS. Only kCompactRead touches the gate.
// kGetRead never acquires it, never waits on its mutex, and never blocks behind a
// compaction thread. When the cap is off (default), Acquire/Release are one relaxed
// load of a bool.
//
// NOT INSTRUMENT-GATED, unlike everything else in this header: ship/no-ship is
// decided on the uninstrumented build, so policy must exist there too.
class IoGate {
public:
    static IoGate& Instance() {
        static IoGate g;
        return g;
    }
    // 0 = unlimited (shipped default; behaviour identical to before this existed).
    int cap() const { return cap_; }

    // Foreground reads never wait on the gate.  They only publish demand and
    // completion so the next large compaction read can leave a bounded service
    // window for point IO.  Counting physical page reads (rather than logical
    // Gets) makes the policy proportional to actual device work.
    void BeginForegroundRead() {
        if (fg_completions_per_compact_ == 0) return;
        foreground_active_.fetch_add(1, std::memory_order_relaxed);
        last_foreground_ns_.store(NowNs(), std::memory_order_relaxed);
    }
    void EndForegroundRead() {
        if (fg_completions_per_compact_ == 0) return;
        foreground_active_.fetch_sub(1, std::memory_order_relaxed);
        foreground_completed_.fetch_add(1, std::memory_order_release);
        last_foreground_ns_.store(NowNs(), std::memory_order_relaxed);
        cv_.notify_all();
    }

    void AcquireCompactRead() {
        if (!enabled_) return;
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            const bool below_cap = inflight_ < cap_;
            const uint64_t completed = foreground_completed_.load(
                std::memory_order_acquire);
            const uint64_t last_ns = last_foreground_ns_.load(
                std::memory_order_relaxed);
            const uint64_t now_ns = NowNs();
            // A database load has no foreground reads and must not be paced.
            // After a read workload stops, the 1ms idle expiry also prevents a
            // compaction waiter from depending on a completion that will never
            // arrive.
            const bool foreground_idle =
                foreground_active_.load(std::memory_order_relaxed) == 0 &&
                (last_ns == 0 || now_ns - last_ns >= kForegroundIdleNs);
            const bool foreground_turn = fg_completions_per_compact_ == 0 ||
                foreground_idle || completed >= next_compact_after_;
            if (below_cap && foreground_turn) {
                ++inflight_;
                // Closed-loop service condition: another large read may launch
                // once this interval has contained the requested amount of
                // foreground progress.  If foreground reads complete freely
                // alongside it there is no artificial gap; if they are
                // starved, admission pauses until they catch up.
                if (!foreground_idle && fg_completions_per_compact_ != 0)
                    next_compact_after_ = completed + fg_completions_per_compact_;
                return;
            }
            cv_.wait_for(lk, std::chrono::milliseconds(1));
        }
    }
    void ReleaseCompactRead() {
        if (!enabled_) return;
        {
            std::lock_guard<std::mutex> lk(m_);
            --inflight_;
        }
        cv_.notify_one();
    }

private:
    IoGate() {
        if (const char* e = std::getenv("AXIOM_CMPRD_MAX")) {
            const long v = std::strtol(e, nullptr, 10);
            if (v > 0) cap_ = static_cast<int>(v);
            else cap_ = 0;   // explicit 0 disables the gate entirely
        }
        if (const char* e = std::getenv("AXIOM_CMPRD_FG_COMPLETIONS")) {
            const unsigned long v = std::strtoul(e, nullptr, 10);
            fg_completions_per_compact_ = static_cast<uint64_t>(v);
        }
        enabled_ = cap_ > 0;
    }
    static uint64_t NowNs() {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    static constexpr uint64_t kForegroundIdleNs = 1000000;  // 1ms
    std::mutex m_;
    std::condition_variable cv_;
    int inflight_ = 0;
    uint64_t next_compact_after_ = 0;  // protected by m_
    // Measured 100M YCSB-A: 64 raised churn 295.4K -> 302.4K ops/s while
    // improving read p99.9 2.011ms -> 1.636ms.  Explicit 0 restores cap-only
    // admission; load workloads automatically bypass this through idle expiry.
    uint64_t fg_completions_per_compact_ = 64;
    std::atomic<uint64_t> foreground_completed_{0};
    std::atomic<uint64_t> last_foreground_ns_{0};
    std::atomic<int> foreground_active_{0};
    // DEFAULT 1, was 0 (= gate disabled). One concurrent compaction read leaves the
    // most device bandwidth for foreground Gets, measured at 100M as reads +16.7%,
    // writes +5.9%, load +5.5%, wall -5.4% versus a cap of 2, with space
    // amplification identical to six digits (1.23644) -- i.e. it changes scheduling,
    // not structure.
    //
    // It is ALSO the configuration under which the TRLMap insert-rebuild skew showed
    // up (one dropped routing entry, chunk 3371). That is a reason to keep it on
    // during development, not to back it out: a fault that reproduces is worth more
    // than a setting that hides one. Note the write rate is NOT the trigger -- clean
    // runs reach the same 2.1-2.6M puts/s peaks as the run that aborted -- so this
    // default is not "running hotter to break things", it is running the fast path
    // and refusing to look away from what it exposes.
    int cap_ = 1;
    bool enabled_ = false;
};

// RAII around one device operation. Bytes are passed at CONSTRUCTION as the
// amount requested; a short read/write is corrected by Settle() so the accounted
// bytes are the bytes actually moved rather than the bytes hoped for.
class IoScope {
public:
    // Admission happens FIRST and outside the instrumentation guard: the gate is
    // policy, and ship/no-ship is decided on the uninstrumented build.
    //
    // The timer starts AFTER the gate is acquired, deliberately. Charging gate-wait
    // time to busy_ns would inflate the class's Little's-law concurrency and its
    // reported per-op latency, i.e. the gate would corrupt the very numbers used to
    // judge it. busy_ns stays device time only.
    IoScope(IoAccount::Class c, size_t bytes) {
        if (c == IoAccount::kCompactRead) {
            IoGate::Instance().AcquireCompactRead();
            gated_ = true;
        } else if (c == IoAccount::kGetRead) {
            IoGate::Instance().BeginForegroundRead();
            foreground_ = true;
        }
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
    void Settle(ssize_t moved) { bytes_ = moved > 0 ? static_cast<size_t>(moved) : 0; }
    ~IoScope() {
        // Stop the clock BEFORE releasing the gate: releasing takes a mutex and
        // notifies a waiter, and that cost is ours, not the device's.
        const uint64_t ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0_).count());
        IoAccount::Counters& k = IoAccount::Instance()[c_];
        k.inflight.fetch_sub(1, std::memory_order_relaxed);
        k.ops.fetch_add(1, std::memory_order_relaxed);
        k.bytes.fetch_add(bytes_, std::memory_order_relaxed);
        k.busy_ns.fetch_add(ns, std::memory_order_relaxed);
        if (cbucket_ >= 0) {
            // Same read, classified by the WORST pressure it actually saw.
            const int64_t qend = IoAccount::Instance()[IoAccount::kCompactRead]
                                     .inflight.load(std::memory_order_relaxed);
            int ebucket = qend <= 0 ? 0
                        : (qend >= IoAccount::kCmpBuckets - 1
                               ? IoAccount::kCmpBuckets - 1
                               : static_cast<int>(qend));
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
        if (gated_) IoGate::Instance().ReleaseCompactRead();
        if (foreground_) IoGate::Instance().EndForegroundRead();
    }
#else
    void Settle(ssize_t) {}
    // The uninstrumented build still needs a destructor, because the gate exists
    // there too. Without this, a capped compaction read would acquire and never
    // release, and the merge would wedge on the first cap-sized batch.
    ~IoScope() {
        if (gated_) IoGate::Instance().ReleaseCompactRead();
        if (foreground_) IoGate::Instance().EndForegroundRead();
    }
#endif
    IoScope(const IoScope&) = delete;
    IoScope& operator=(const IoScope&) = delete;

private:
#if AXIOM_INSTRUMENT
    IoAccount::Class c_;
    size_t bytes_;
    std::chrono::steady_clock::time_point t0_;
    int cbucket_ = -1;   // >=0 only for kGetRead: compaction-read depth at issue
    int wbucket_ = -1;   // >=0 only for kGetRead AT q0: write depth at issue
    long nivcsw0_ = 0;        // involuntary ctx switches at issue (sampled)
    bool sampled_preempt_ = false;
#endif
    bool gated_ = false;   // present in BOTH builds: the gate is policy, not metrics
    bool foreground_ = false;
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
