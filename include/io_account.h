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
#include <cstddef>
#include <cstdint>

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

    static const char* Name(Class c) {
        switch (c) {
            case kGetRead: return "get-rd";
            case kCompactRead: return "cmp-rd";
            case kCompactWrite: return "cmp-wr";
            case kFlushWrite: return "flu-wr";
            case kWalWrite: return "wal-wr";
            default: return "?";
        }
    }

private:
    IoAccount() = default;
    Counters c_[kNumClasses];
};

// RAII around one device operation. Bytes are passed at CONSTRUCTION as the
// amount requested; a short read/write is corrected by Settle() so the accounted
// bytes are the bytes actually moved rather than the bytes hoped for.
class IoScope {
public:
#if AXIOM_INSTRUMENT
    IoScope(IoAccount::Class c, size_t bytes)
        : c_(c), bytes_(bytes), t0_(std::chrono::steady_clock::now()) {
        IoAccount::Instance()[c_].inflight.fetch_add(1, std::memory_order_relaxed);
    }
#else
    IoScope(IoAccount::Class, size_t) {}
#endif
    // Record what actually moved. Negative (error) accounts zero bytes but still
    // charges the time, which is correct: a failed read occupied the device.
#if AXIOM_INSTRUMENT
    void Settle(ssize_t moved) { bytes_ = moved > 0 ? static_cast<size_t>(moved) : 0; }
    ~IoScope() {
        const uint64_t ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0_).count());
        IoAccount::Counters& k = IoAccount::Instance()[c_];
        k.inflight.fetch_sub(1, std::memory_order_relaxed);
        k.ops.fetch_add(1, std::memory_order_relaxed);
        k.bytes.fetch_add(bytes_, std::memory_order_relaxed);
        k.busy_ns.fetch_add(ns, std::memory_order_relaxed);
    }
#else
    void Settle(ssize_t) {}
#endif
    IoScope(const IoScope&) = delete;
    IoScope& operator=(const IoScope&) = delete;

private:
#if AXIOM_INSTRUMENT
    IoAccount::Class c_;
    size_t bytes_;
    std::chrono::steady_clock::time_point t0_;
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

}  // namespace axiom
