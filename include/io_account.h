#pragma once

#include <atomic>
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
    IoScope(IoAccount::Class c, size_t bytes)
        : c_(c), bytes_(bytes), t0_(std::chrono::steady_clock::now()) {
        IoAccount::Instance()[c_].inflight.fetch_add(1, std::memory_order_relaxed);
    }
    // Record what actually moved. Negative (error) accounts zero bytes but still
    // charges the time, which is correct: a failed read occupied the device.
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
    IoScope(const IoScope&) = delete;
    IoScope& operator=(const IoScope&) = delete;

private:
    IoAccount::Class c_;
    size_t bytes_;
    std::chrono::steady_clock::time_point t0_;
};

}  // namespace axiom
