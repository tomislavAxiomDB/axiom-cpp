#pragma once

#include "optional_compaction_mode.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <optional>

namespace axiom {

// Control-plane only; Database serializes sampling/claims. No foreground lock,
// timer, queue or per-key state. This admits OPTIONAL work, never required
// promotion/flush progress. A started job drains even if scan demand disappears.
// Admission follows foreground scan BYTES versus point-read BYTES, not a
// token balance, demand-age timer or fixed job-size horizon. All legal targets
// are compared against the same current pressure snapshot.
class ScanFoldPolicy {
public:
    explicit ScanFoldPolicy(OptionalCompactionMode mode = OptionalCompactionMode::kLegacy)
        : mode_(mode) { (void)OptionalCompactionModeName(mode); }
    OptionalCompactionMode mode() const { return mode_; }
    static constexpr uint64_t kSampleNs = 200000000;
    struct Sample {
        uint64_t now_ns = 0, scans = 0, gets = 0, runs = 0, pages = 0, get_pages = 0;
        uint64_t scan_io_pages = 0, scan_io_ns = 0, get_io_pages = 0, get_io_ns = 0;
        uint64_t scan_io_ops = 0, get_io_ops = 0;
        uint64_t outstanding_scan_transfers = 0;
        uint64_t process_cpu_ns = 0;
        uint32_t cpu_count = 1;
        uint64_t geometry_epoch = 0;
        bool merge_active = false;
        uint64_t writes = 0, write_bytes = 0;
        uint32_t write_pressure_pct = 0;
    };
    struct Target {
        uint64_t work_pages = 0; // complete read+write cost, including a resident
        uint32_t removed_runs = 0;
        // New source payload, excluding the resident. Zero denotes an
        // ordinary non-resident target with no repeated resident rewrite.
        uint64_t incoming_pages = 0;
        // Legacy prices geometry exceptions only; paced prices every resident
        // rewrite, including those that meet the ordinary geometric batch.
        bool requires_pressure_funding = false;
    };

    bool NeedsSample(uint64_t now_ns) const {
        return previous_.now_ns == 0 || now_ns < previous_.now_ns ||
            now_ns - previous_.now_ns >= kSampleNs;
    }

    void Observe(const Sample& sample) {
        if (!NeedsSample(sample.now_ns)) return;
        if (previous_.now_ns == 0 || sample.now_ns <= previous_.now_ns ||
            sample.scans < previous_.scans || sample.gets < previous_.gets ||
            sample.runs < previous_.runs || sample.pages < previous_.pages ||
            sample.get_pages < previous_.get_pages || sample.scan_io_ns < previous_.scan_io_ns ||
            sample.get_io_ns < previous_.get_io_ns || sample.scan_io_pages < previous_.scan_io_pages ||
            sample.get_io_pages < previous_.get_io_pages || sample.scan_io_ops < previous_.scan_io_ops ||
            sample.get_io_ops < previous_.get_io_ops || sample.process_cpu_ns < previous_.process_cpu_ns ||
            sample.writes < previous_.writes || sample.write_bytes < previous_.write_bytes) {
            *this = ScanFoldPolicy{mode_};
            previous_ = sample;
            return;
        }
        // Pressure is global, not attached to a tier number. Geometry changes
        // only rerank current targets; they must not erase foreground evidence.
        const double seconds = static_cast<double>(sample.now_ns - previous_.now_ns) / 1e9;
        const double scans = static_cast<double>(sample.scans - previous_.scans);
        const double pages = static_cast<double>(sample.pages - previous_.pages);
        const double runs = static_cast<double>(sample.runs - previous_.runs);
        const double point_pages = static_cast<double>(sample.get_io_pages - previous_.get_io_pages);
        const double gets = static_cast<double>(sample.gets - previous_.gets);
        // Coalescing removes a cursor's startup page, not the useful payload
        // that a long scan still has to return. Do not credit all continuation
        // pages merely because they came from several runs. Cache hits reduce
        // estimated device relief through the observed physical-page fraction.
        const double excess_runs = std::max(0.0, runs - scans);
        const double pages_per_run = runs > 0 ? std::min(1.0, pages / runs) : 0;
        const double avoidable_pages = std::min(pages, excess_runs * pages_per_run);
        const double io_pages = static_cast<double>(sample.scan_io_pages - previous_.scan_io_pages);
        // A waiting physical wave remains demand. In particular, feedback that
        // withholds scan replenishment must not erase its own pressure merely
        // because no wave finishes during this observation. Point traffic
        // below is still observed normally and can immediately dominate it.
        const bool pending_without_completion = sample.outstanding_scan_transfers != 0 &&
            scans == 0 && sample.scan_io_ops == previous_.scan_io_ops;
        const double io_fraction = pages > 0 ? std::min(1.0, io_pages / pages) : 0;
        const double alpha = 1.0 - std::exp(-seconds / 1.0);
        write_rate_ = static_cast<double>(sample.writes - previous_.writes) / seconds;
        const double write_bytes = static_cast<double>(sample.write_bytes - previous_.write_bytes) / seconds;
        // Rising competing demand takes effect in this sample; only release
        // is smoothed. These are successful foreground KV bytes, never our
        // own compaction writes or unrelated instances' device traffic.
        write_bytes_per_sec_ = write_bytes > write_bytes_per_sec_ ? write_bytes
            : write_bytes_per_sec_ + alpha * (write_bytes - write_bytes_per_sec_);
        write_pressure_pct_ = sample.write_pressure_pct;
        if (!pending_without_completion) {
            scan_rate_ += alpha * (scans / seconds - scan_rate_);
            avoidable_rate_ += alpha * (avoidable_pages * io_fraction / seconds - avoidable_rate_);
            pages_per_run_ += alpha * (pages_per_run * io_fraction - pages_per_run_);
        }
        get_rate_ = gets / seconds;

        // Both sides are foreground device BYTES/SECOND. Timing a multi-page
        // scan wave once but each Get separately previously inverted this
        // ratio: the mixed workload read ~2 GiB/s for scans and ~0.45 GiB/s for
        // Gets, yet its summed-wait share was only31%. Wait/service time belongs
        // in the independent interference guard below, never in demand.
        // Neither compaction, flush nor WAL bytes enter this comparison.
        // Traffic mix and target benefit are different: the full scan byte
        // stream determines pressure; only removable startup pages determine
        // ReliefPerWorkPage. Discounting both suppressed valid mixed folds.
        const double scan_pressure = pending_without_completion ? scan_pressure_
            : io_pages * 4096.0 / seconds;
        const double point_pressure = point_pages * 4096.0 / seconds;
        scan_read_bytes_per_sec_ = scan_pressure;
        // React immediately to rising point traffic; smooth only its release.
        // This cannot bank old scan demand across a point-heavy workload switch.
        const double share = scan_pressure + point_pressure > 0
            ? scan_pressure / (scan_pressure + point_pressure) : 0;
        scan_pressure_share_ = share < scan_pressure_share_ ? share
            : scan_pressure_share_ + alpha * (share - scan_pressure_share_);
        scan_pressure_ = scan_pressure;
        point_pressure_ = point_pressure;

        const double cpu_cores = static_cast<double>(sample.process_cpu_ns - previous_.process_cpu_ns) /
            static_cast<double>(sample.now_ns - previous_.now_ns);
        cpu_utilization_ = cpu_cores / std::max<uint32_t>(1, sample.cpu_count);
        const bool cpu_headroom = cpu_utilization_ < 0.85;
        auto service_ok = [&](uint64_t ops_now, uint64_t ops_before,
                              uint64_t ns_now, uint64_t ns_before, double& floor, double& ratio) {
            if (ops_now == ops_before) { ratio = 0; return true; }
            const double latency = static_cast<double>(ns_now - ns_before) /
                static_cast<double>(ops_now - ops_before);
            // Latency per completed wave/request, not per page: reading more
            // pages together must not manufacture an unrealistically low floor.
            // Learn only without a merge: its interference must never become
            // the new "healthy" baseline. Adapt to a stable workload change
            // (e.g. hot point-only -> mixed scans/gets) in seconds, not to the
            // all-time minimum. Otherwise normal foreground contention or a
            // different request mix can prohibit profitable folds forever.
            if (!sample.merge_active)
                floor = floor == 0 ? latency :
                    floor + (1.0 - std::exp(-seconds / 5.0)) * (latency - floor);
            ratio = floor == 0 ? 0 : latency / floor;
            return ratio <= 1.5;
        };
        const bool scan_headroom = service_ok(sample.scan_io_ops, previous_.scan_io_ops,
            sample.scan_io_ns, previous_.scan_io_ns, scan_service_floor_, scan_service_ratio_);
        const bool get_headroom = service_ok(sample.get_io_ops, previous_.get_io_ops,
            sample.get_io_ns, previous_.get_io_ns, get_service_floor_, get_service_ratio_);
        const bool service_headroom = scan_headroom && get_headroom;
        if (!pending_without_completion)
            recent_scans_ = scans > 0 && avoidable_pages > 0 && io_pages > 0;
        healthy_windows_ = recent_scans_ && cpu_headroom && service_headroom &&
            scan_pressure_share_ > 0.5
            ? std::min(healthy_windows_ + 1u, 2u) : 0u;
        if (!recent_scans_) {
            scan_pressure_share_ = 0;
            // No stale benefit rate may justify a job immediately after a
            // demand switch. This is a current-pressure estimate, not history
            // that jobs spend or that a completed upper fold can erase.
            scan_rate_ = avoidable_rate_ = pages_per_run_ = 0;
        }
        previous_ = sample;
    }

    bool Eligible() const {
        // Coalesce while scan byte traffic dominates competing point reads
        // AND a candidate removes physical startup work. As fan-out falls (or point pressure rises), this naturally
        // stops admitting optional jobs. Required writes never consult it.
        return recent_scans_ && healthy_windows_ >= 2 && scan_pressure_share_ > 0.5;
    }
    double ReliefPerWorkPage(const Target& target) const {
        const double benefit = ReliefBytesPerSecond(target) / 4096.0;
        return target.work_pages != 0 && target.removed_runs != 0
            ? benefit / static_cast<double>(target.work_pages) : 0;
    }
    bool CanStart(const Target& target) const {
        return Eligible() && write_pressure_pct_ < 100 && ReliefPerWorkPage(target) > 0 &&
            ((!target.requires_pressure_funding &&
              (mode_ == OptionalCompactionMode::kLegacy || target.incoming_pages == 0)) ||
             CanFundRewrite(target));
    }
    double ReliefBytesPerSecond(const Target& target) const {
        return 4096.0 * std::min(avoidable_rate_,
            scan_rate_ * target.removed_runs * pages_per_run_);
    }
    double RepeatedRewriteBytesPerSecond(const Target& target) const {
        // Estimate the cost of maintaining this coalescence under current
        // writes: foreground bytes/s times COMPLETE read+write amplification.
        // Charge every write, including overwrites, rather than only net growth.
        return target.incoming_pages != 0
            ? write_bytes_per_sec_ * (static_cast<double>(target.work_pages) /
                                      static_cast<double>(target.incoming_pages))
            : 2.0 * write_bytes_per_sec_;
    }
    bool CanFundRewrite(const Target& target) const {
        return target.incoming_pages != 0 && target.work_pages != 0 &&
            target.incoming_pages <= target.work_pages / 2 &&
            (mode_ == OptionalCompactionMode::kLegacy
                ? ReliefBytesPerSecond(target) > point_pressure_ + RepeatedRewriteBytesPerSecond(target)
                : FundedReliefBytesPerSecond(target) > RepeatedRewriteBytesPerSecond(target));
    }
    double FundedReliefBytesPerSecond(const Target& target) const {
        // Competing traffic discounts usable scan benefit continuously. Do
        // not charge ALL unrelated point bytes as a fixed cost of each job.
        return mode_ == OptionalCompactionMode::kLegacy
            ? ReliefBytesPerSecond(target) - point_pressure_
            : ReliefBytesPerSecond(target) * OptionalIoShare();
    }
    // Optional payload-I/O concurrency, not a foreground request gate.
    // A zero share still permits one completed I/O at a time in the executor;
    // shutdown and newly required space dependencies bypass it altogether.
    double OptionalIoShare() const {
        if (scan_pressure_ == 0 && point_pressure_ == 0 && write_rate_ == 0) return 1;
        if (write_pressure_pct_ >= 100) return 0;
        if (scan_pressure_ <= 0) return 0;
        // Admission prices hypothetical REPEATED rewrites. Execution must not
        // count those repetitions as competing current traffic: doing so made
        // an E-like job serialize its I/O despite no Gets and ~1MiB/s writes.
        // Raw successful KV bytes represent actual write demand; charge one
        // read+write pair conservatively, with pipeline backlog independently
        // protecting required drain above. This is not measured device bytes
        // or an exact bandwidth reservation. Point latency supplies feedback.
        const double competition = point_pressure_ + 2.0 * write_bytes_per_sec_;
        return std::clamp(scan_pressure_ / (scan_pressure_ + competition), 0.0, 1.0) /
            std::max(1.0, get_service_ratio_);
    }
    std::optional<double> OptionalIoByteRate() const {
        // Retain established pure-scan, point-only and idle completion
        // behavior. Mixed reads bound issued bytes as well as concurrency.
        // Explicit zero means wait, never unlimited under write pressure.
        if (mode_ == OptionalCompactionMode::kLegacy || point_pressure_ <= 0 || scan_pressure_ <= 0)
            return std::nullopt;
        return (scan_pressure_ + point_pressure_) * OptionalIoShare();
    }
    bool Prefer(const Target& a, const Target& b) const {
        const double gain_a = ReliefPerWorkPage(a), gain_b = ReliefPerWorkPage(b);
        if (gain_a != gain_b) return gain_a > gain_b;
        return a.work_pages < b.work_pages;
    }
    // Return count when no legal target relieves the current dominant pressure.
    // The caller supplies one snapshot of ALL legal topology choices, including
    // L0 close and young-resident replacement, and revalidates before claiming.
    size_t Select(const Target* targets, size_t count) const {
        size_t best = count;
        for (size_t i = 0; i < count; ++i) {
            if (!CanStart(targets[i])) continue;
            if (best == count || Prefer(targets[i], targets[best])) best = i;
        }
        return best;
    }
    double ScanRate() const { return scan_rate_; }
    double GetRate() const { return get_rate_; }
    double ScanReadBytesPerSecond() const { return scan_read_bytes_per_sec_; }
    double AvoidableScanBytesPerSecond() const { return avoidable_rate_ * 4096.0; }
    // Pressure getters are BYTES/SECOND, not summed thread time or device load.
    double ScanPressureShare() const { return scan_pressure_share_; }
    double ScanPressure() const { return scan_pressure_; }
    double PointPressure() const { return point_pressure_; }
    double WriteRate() const { return write_rate_; }
    double WriteBytesPerSecond() const { return write_bytes_per_sec_; }
    double CpuUtilization() const { return cpu_utilization_; }
    double ScanServiceRatio() const { return scan_service_ratio_; }
    double GetServiceRatio() const { return get_service_ratio_; }

private:
    friend struct ScanFoldPolicyTestPeer;
    OptionalCompactionMode mode_;
    Sample previous_;
    double scan_pressure_share_ = 0, scan_pressure_ = 0, point_pressure_ = 0;
    double scan_rate_ = 0, get_rate_ = 0, avoidable_rate_ = 0, pages_per_run_ = 0;
    double scan_read_bytes_per_sec_ = 0;
    double write_rate_ = 0, write_bytes_per_sec_ = 0;
    uint32_t write_pressure_pct_ = 0;
    double scan_service_floor_ = 0, get_service_floor_ = 0;
    double cpu_utilization_ = 0, scan_service_ratio_ = 0, get_service_ratio_ = 0;
    uint32_t healthy_windows_ = 0;
    bool recent_scans_ = false;
};

}  // namespace axiom
