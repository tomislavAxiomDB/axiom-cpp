#pragma once
// PER-SECOND READ METRICS DURING THE SWEEP PHASES.
//
// WHY THIS EXISTS. The churn reporter in src/main.cpp starts AFTER the post-load sweep
// and stops BEFORE the at-rest sweep, so both quiesced read phases emitted only progress
// lines -- no gseg, no io[], no queue depth. That made the ONE regime where reads run with
// zero write interference the one regime we could not measure. The at-rest read-path
// conclusion had to be INFERRED from sweep progress deltas (Gets/s) rather than measured,
// and the inference had a hole: comparing our Gets/s against fio's reads/s is a population
// mismatch, and intervals reading >100% of the fio ceiling are only explicable if
// reads/Get < 1. This emits reads/Get directly, which settles it.
//
// ADDITIVE ON PURPOSE. It does not touch the churn reporter, whose output every A/B
// measurement depends on. It reads the same public counters and differences its own
// snapshots, so a bug here cannot corrupt the churn path.
//
// COST. One thread, waking once per period, doing 7 relaxed loads plus one IoAccount
// snapshot. Negligible against an 8-thread read sweep -- but it is a HARNESS thread, so
// it SLEEPS rather than spins (a yield() loop cost 2.3 cores once already).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>

#include "bucket_metadata.h"
#include "database.h"
#include "io_account.h"
#include "vma_name.h"

namespace axiom {

class SweepReporter {
public:
    // nthreads = the sweep's reader-thread count, so the Little's-law depth prediction
    // (nthreads * t_dev/t_total) can be compared against the measured qd on the same line.
    SweepReporter(const Database& db, const char* label, int nthreads,
                  double period_s = 1.0)
        : db_(db), label_(label), n_(nthreads), period_s_(period_s) {
        th_ = std::thread([this] { Run(); });
    }
    ~SweepReporter() {
        stop_.store(true, std::memory_order_relaxed);
        if (th_.joinable()) th_.join();
    }
    SweepReporter(const SweepReporter&) = delete;
    SweepReporter& operator=(const SweepReporter&) = delete;

private:
    // Segment indices. These mirror Database::GetSeg's declaration order
    // (kGetResolve, kGetOpen, kGetPread, kGetTotal, kGetMem, kGetFqmx, kGetProbe);
    // used positionally so this header does not depend on that enum's visibility.
    // The static_assert below turns any reordering or growth into a compile error
    // rather than plausible-looking wrong numbers -- the same failure that once
    // produced res=264.1us against a true 1-2us.
    enum { S_RES = 0, S_OPEN, S_PREAD, S_TOT, S_MEM, S_FQMX, S_PROBE, S_COUNT };
    static_assert(Database::kGetSegPublicCount == S_COUNT,
                  "Database::GetSeg changed: update SweepReporter's indices");

    void Run() {
        pthread_setname_np(pthread_self(), "axiom-swrep");
        NameCurrentThreadStack();
        uint64_t pn[S_COUNT], pns[S_COUNT];
        for (int i = 0; i < S_COUNT; ++i) {
            const auto g = db_.GetSegment(i);
            pn[i] = g.count; pns[i] = g.total_ns;
        }
        auto pio = IoAccount::Instance().Snapshot();
        // Fence-resolution counters: ~23% of at-rest reader CPU is one operation
        // (decompress a chunk's separator stream, then linearly walk it). These say
        // WHICH part -- cache misses (real zstd work), cache hits (blob memcmp + a full
        // copy of the stream), or the walk itself -- so the fix targets the right one.
        auto& F = BucketMetadata::Fence();
        uint64_t pfc = F.calls.load(std::memory_order_relaxed);
        uint64_t pfh = F.chunk_hits.load(std::memory_order_relaxed);
        uint64_t pfm = F.chunk_misses.load(std::memory_order_relaxed);
        uint64_t pfs = F.seps_walked.load(std::memory_order_relaxed);
        uint64_t pfl = F.linear_path.load(std::memory_order_relaxed);
        uint64_t pfsp = F.span_total.load(std::memory_order_relaxed);
        uint64_t pfch = F.chunks_total.load(std::memory_order_relaxed);
        const auto t0 = std::chrono::steady_clock::now();

        while (!stop_.load(std::memory_order_relaxed)) {
            // Sleep in slices so the destructor is not held up for a whole period.
            const int slices = static_cast<int>(period_s_ * 20.0);
            for (int i = 0; i < slices && !stop_.load(std::memory_order_relaxed); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (stop_.load(std::memory_order_relaxed)) break;

            uint64_t dn[S_COUNT], dns[S_COUNT];
            for (int i = 0; i < S_COUNT; ++i) {
                const auto g = db_.GetSegment(i);
                dn[i] = g.count - pn[i]; dns[i] = g.total_ns - pns[i];
                pn[i] = g.count; pns[i] = g.total_ns;
            }
            const auto io = IoAccount::Instance().Snapshot();
            const int C = static_cast<int>(IoAccount::kGetRead);
            const double wall_s =
                (io.wall_ns - pio.wall_ns) / 1e9;
            const uint64_t d_ops   = io.ops[C]     - pio.ops[C];
            const uint64_t d_bytes = io.bytes[C]   - pio.bytes[C];
            const uint64_t d_busy  = io.busy_ns[C] - pio.busy_ns[C];
            // Keep the PREVIOUS snapshot: the background-channel deltas below need it,
            // and pio is about to be overwritten. Computing them against pio after the
            // assignment would silently yield zero for every channel -- a quiesced-looking
            // line regardless of what compaction was actually doing.
            const auto prev = pio;
            pio = io;
            if (wall_s <= 0.0) continue;

            // NOTHING happened this period (sweep finished, or between phases): stay
            // silent rather than print a line of zeroes that looks like a stall.
            if (dn[S_TOT] == 0 && d_ops == 0) continue;

            const double mean = [&](int i) {
                return dn[i] ? (double)dns[i] / (double)dn[i] / 1000.0 : 0.0;
            }(S_TOT);
            const double gets_s  = dn[S_TOT] / wall_s;
            const double reads_s = d_ops / wall_s;
            // reads PER GET -- the number the Gets/s-vs-reads/s comparison lacked.
            const double rpg     = dn[S_TOT] ? (double)d_ops / (double)dn[S_TOT] : 0.0;
            const double mib_s   = (double)d_bytes / 1048576.0 / wall_s;
            // Little's-law concurrency: device-busy time per unit wall time, the same
            // busy/wall definition the churn reporter's io[...qdN...] uses.
            const double qd      = (double)d_busy / (wall_s * 1e9);
            const double pread_us = dn[S_PREAD]
                ? (double)dns[S_PREAD] / (double)dn[S_PREAD] / 1000.0 : 0.0;
            // t_dev  = per-Get time with a device read outstanding = reads/Get * pread
            // t_nond = the rest of the Get (TRLMap resolve, memtable probe, fd, residual)
            // depth  = threads * t_dev/t_total, the Little's-law prediction to compare
            //          against the measured qd on this same line.
            // Fence-resolution deltas for this period.
            const uint64_t fc = F.calls.load(std::memory_order_relaxed);
            const uint64_t fh = F.chunk_hits.load(std::memory_order_relaxed);
            const uint64_t fm = F.chunk_misses.load(std::memory_order_relaxed);
            const uint64_t fs = F.seps_walked.load(std::memory_order_relaxed);
            const uint64_t fl = F.linear_path.load(std::memory_order_relaxed);
            const uint64_t d_fc = fc - pfc, d_fh = fh - pfh, d_fm = fm - pfm;
            const uint64_t d_fs = fs - pfs, d_fl = fl - pfl;
            pfc = fc; pfh = fh; pfm = fm; pfs = fs; pfl = fl;
            const double d_fc_per_get = dn[S_TOT] ? (double)d_fc / (double)dn[S_TOT] : 0.0;
            const double hitpct = (d_fh + d_fm) ? 100.0 * (double)d_fh / (double)(d_fh + d_fm) : 0.0;
            const double seps_per_call = d_fc ? (double)d_fs / (double)d_fc : 0.0;
            const uint64_t fsp = F.span_total.load(std::memory_order_relaxed);
            const uint64_t fch = F.chunks_total.load(std::memory_order_relaxed);
            const uint64_t d_fsp = fsp - pfsp, d_fch = fch - pfch;
            pfsp = fsp; pfch = fch;
            // span/call = pages the walk may traverse; nchunks = chunks in the run.
            // If seps/call ~ span/call the walk is span-bound (shrink chunks); if
            // seps/call >> span/call the loop is not bounded the way the code reads.
            const double span_per_call = d_fc ? (double)d_fsp / (double)d_fc : 0.0;
            const double nchunks = d_fc ? (double)d_fch / (double)d_fc : 0.0;

            const double t_dev  = rpg * pread_us;
            const double t_nond = mean - t_dev;
            const double depth  = mean > 0.0 ? n_ * t_dev / mean : 0.0;

            std::ostringstream o;
            o << std::fixed << std::setprecision(1);
            o << "  [" << std::setprecision(3)
              << std::chrono::duration<double>(
                     std::chrono::steady_clock::now() - t0).count()
              << " s] " << label_ << "-rd"
              << std::setprecision(0)
              << " gets/s=" << gets_s
              << " reads/s=" << reads_s
              << std::setprecision(3) << " reads/get=" << rpg
              << std::setprecision(1)
              << " get-rd=" << mib_s << "MiB/s"
              << " qd=" << qd
              << " pread=" << pread_us << "us"
              << " tot=" << mean << "us"
              << " t_dev=" << t_dev << "us"
              << " t_nondev=" << t_nond << "us"
              << " predqd=" << depth << "/" << n_
              // BACKGROUND CHANNELS. Without these the line cannot say whether the phase
              // is actually quiesced: the post-load sweep can overlap compaction still
              // draining from the load, and reading "at rest" numbers off a window that
              // secretly had cmp-rd active is exactly the population error that made the
              // first at-rest estimate (92.8%) wrong.
              << " | bg[cmp-rd=" << bg(prev, io, IoAccount::kCompactRead, wall_s)
              << " cmp-wr=" << bg(prev, io, IoAccount::kCompactWrite, wall_s)
              << " flu-wr=" << bg(prev, io, IoAccount::kFlushWrite, wall_s)
              << " wal-wr=" << bg(prev, io, IoAccount::kWalWrite, wall_s) << "]"
              << " | fence[calls/get=" << std::setprecision(2) << d_fc_per_get
              << " hit%=" << std::setprecision(1) << hitpct
              << " seps/call=" << std::setprecision(1) << seps_per_call
              << " span/call=" << span_per_call
              << " nchunks=" << std::setprecision(0) << nchunks
              << " linear=" << d_fl << "]"
              << std::setprecision(1)
              << " | res=" << mean_of(dn, dns, S_RES)
              << " mem=" << mean_of(dn, dns, S_MEM)
              << " fd=" << mean_of(dn, dns, S_OPEN)
              << " probe=" << mean_of(dn, dns, S_PROBE)
              << " fqmx=" << mean_of(dn, dns, S_FQMX);
            std::cout << o.str() << std::endl;
        }
    }

    static double mean_of(const uint64_t* dn, const uint64_t* dns, int i) {
        return dn[i] ? (double)dns[i] / (double)dn[i] / 1000.0 : 0.0;
    }

    // MiB/s on a background channel between two snapshots. Bytes, not ops, because the
    // channels use different unit sizes (4KiB foreground vs 64KiB-1MiB compaction) and
    // only bytes are commensurable across them.
    static double bg(const IoAccount::Sample& a, const IoAccount::Sample& b,
                     IoAccount::Class c, double wall_s) {
        const int i = static_cast<int>(c);
        return wall_s > 0.0
            ? (double)(b.bytes[i] - a.bytes[i]) / 1048576.0 / wall_s : 0.0;
    }

    const Database& db_;
    const char* label_;
    double n_;
    double period_s_;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

}  // namespace axiom
