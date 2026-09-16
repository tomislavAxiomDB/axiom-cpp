#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace axiom::detail {

// Completion-backed aggregate service, measured in the union of owned flush
// intervals. A completed job contributes its bytes/duration over that finished
// interval; unfinished jobs receive no speculative progress. Overlapping jobs
// add their work, but elapsed busy time is counted only once.
//
// The caller serializes every Begin/Finish (no internal lock or allocation).
// Each Begin token must be finished exactly once, including failures (bytes=0).
// Tokens are union-clock positions, not unique IDs: simultaneous starts may
// return identical tokens. Range/active checks cannot authenticate duplicates.
// This estimator is advisory; it neither grants memory nor changes hard gates.
class FlushServiceRateEstimator {
public:
    struct Sample {
        uint64_t bps = 0;             // aggregate: retired bytes / busy time
        uint64_t decay_period_ns = 0;
        uint64_t last_success_ns = 0;
        // Per-job service rate: one job's retired bytes over its own service
        // duration, EWMA over successful jobs. Under-supplied service makes the
        // aggregate rate above equal the ARRIVAL rate (busy time is wall time
        // with one job active), so a pacer fed by it pins writers to whatever
        // they were already doing. job_bps times the parallel slots the memory
        // bound grants is the pipeline's actual retire capacity.
        uint64_t job_bps = 0;
    };

    uint64_t Begin(uint64_t now_ns) {
        if (active_jobs_ == std::numeric_limits<uint64_t>::max())
            throw std::overflow_error("flush service active count overflow");
        Advance(now_ns);
        if (active_jobs_ == 0) {
            epoch_start_busy_ns_ = busy_ns_;
            if (initialized_) {
                // No outstanding token crosses this horizon change. Preserve
                // the unrounded rate as the new epoch's prior, so changing q
                // cannot itself change the estimated rate. Idle time earns no
                // bytes, consumes no busy time, and never refreshes success.
                const double prior = RateBytesPerNs();
                SetQuantum(next_quantum_ns_);
                weighted_bytes_ = prior * tau_ns_;
                weighted_busy_ns_ = tau_ns_;
            }
        }
        ++active_jobs_;
        return busy_ns_;
    }

    Sample Finish(uint64_t token, uint64_t now_ns,
                  uint64_t successful_retired_bytes) {
        if (active_jobs_ == 0)
            throw std::logic_error("flush service finish without active job");
        // Validate against the last issued clock, before Advance could turn
        // a fabricated future token into an apparently valid old timestamp.
        if (token < epoch_start_busy_ns_ || token > busy_ns_)
            throw std::logic_error("flush service token outside active epoch");
        Advance(now_ns);
        const uint64_t duration_ns = busy_ns_ - token;
        if (successful_retired_bytes != 0 && duration_ns != 0) {
            if (!initialized_) {
                SetQuantum(duration_ns);
                // No earlier successful job exists. Include all owned busy
                // time in this epoch, including unsuccessful overlapping work.
                const double elapsed = static_cast<double>(
                    busy_ns_ - epoch_start_busy_ns_);
                weighted_busy_ns_ = tau_ns_ * -std::expm1(-elapsed / tau_ns_);
                weighted_bytes_ = 0;
                initialized_ = true;
            }
            const double scaled_duration =
                static_cast<double>(duration_ns) / tau_ns_;
            // Integral of the job's constant measured bytes/duration over its
            // already completed interval, exponentially weighted at this time.
            // expm1 keeps tiny intervals stable; this factor lies in (0,1].
            const double interval_weight =
                -std::expm1(-scaled_duration) / scaled_duration;
            weighted_bytes_ += static_cast<double>(successful_retired_bytes) *
                               interval_weight;
            next_quantum_ns_ = std::max(duration_ns, kMinimumQuantumNs);
            last_success_ns_ = now_ns;
            const double this_job = static_cast<double>(successful_retired_bytes) *
                                    1e9 / static_cast<double>(duration_ns);
            job_bps_ = job_bps_ > 0 ? job_bps_ + (this_job - job_bps_) * 0.25 : this_job;
        }
        --active_jobs_;
        // A failed or zero-duration job contributes no bytes and does not
        // refresh last_success_ns_. Its elapsed busy time still ages the rate.
        return Snapshot();
    }

    uint64_t active_jobs() const noexcept { return active_jobs_; }

private:
    // Preserve the old measurement's one-millisecond minimum. q is a flush
    // duration. exp(-q/tau)=7/8 reproduces the previous EWMA's forgetting over
    // one q of continuously busy service. This smoothing horizon stays frozen
    // within an epoch; the independent stale-rate timeout follows the latest
    // successful duration instead of keeping the first job's latency forever.
    static constexpr uint64_t kMinimumQuantumNs = 1000000;
    static constexpr double kLogEightSevenths = 0.13353139262452262315;

    void SetQuantum(uint64_t duration_ns) {
        quantum_ns_ = std::max(duration_ns, kMinimumQuantumNs);
        tau_ns_ = static_cast<double>(quantum_ns_) / kLogEightSevenths;
    }

    void Advance(uint64_t now_ns) {
        if (!clock_started_) {
            last_wall_ns_ = now_ns;
            clock_started_ = true;
            return;
        }
        if (now_ns < last_wall_ns_)
            throw std::logic_error("flush service clock moved backwards");
        const uint64_t elapsed_ns = now_ns - last_wall_ns_;
        if (active_jobs_ != 0) {
            if (elapsed_ns > std::numeric_limits<uint64_t>::max() - busy_ns_)
                throw std::overflow_error("flush service busy clock overflow");
            busy_ns_ += elapsed_ns;
            if (initialized_ && elapsed_ns != 0) {
                const double scaled = static_cast<double>(elapsed_ns) / tau_ns_;
                const double retained = std::exp(-scaled);
                weighted_bytes_ *= retained;
                weighted_busy_ns_ = retained * weighted_busy_ns_ +
                                    tau_ns_ * -std::expm1(-scaled);
            }
        }
        last_wall_ns_ = now_ns;
    }

    double RateBytesPerNs() const {
        if (!initialized_) return 0;
        if (!(weighted_busy_ns_ > 0) || !std::isfinite(weighted_busy_ns_) ||
            !(weighted_bytes_ >= 0) || !std::isfinite(weighted_bytes_))
            throw std::overflow_error("flush service nonfinite accumulator");
        return weighted_bytes_ / weighted_busy_ns_;
    }

    Sample Snapshot() const {
        if (!initialized_) return {};
        const double rate = RateBytesPerNs() * 1000000000.0;
        if (!std::isfinite(rate) || rate < 0)
            throw std::overflow_error("flush service nonfinite rate");
        // double(UINT64_MAX) rounds upward on ordinary platforms; test before
        // conversion, so neither that boundary nor an oversized rate invokes
        // an out-of-range floating-to-integer conversion.
        const uint64_t bps = rate >= static_cast<double>(
                std::numeric_limits<uint64_t>::max())
            ? std::numeric_limits<uint64_t>::max()
            : static_cast<uint64_t>(rate);
        // Never derive one-job silence tolerance from aggregate bps: that
        // would shorten it with concurrency. Unlike tau, this advisory timeout
        // can follow current service duration without reweighting history.
        const uint64_t job = !std::isfinite(job_bps_) || job_bps_ < 0 ? 0
            : job_bps_ >= static_cast<double>(std::numeric_limits<uint64_t>::max())
                ? std::numeric_limits<uint64_t>::max()
                : static_cast<uint64_t>(job_bps_);
        return {bps, next_quantum_ns_, last_success_ns_, job};
    }

    uint64_t last_wall_ns_ = 0;
    uint64_t busy_ns_ = 0;
    uint64_t active_jobs_ = 0;
    uint64_t epoch_start_busy_ns_ = 0;
    uint64_t quantum_ns_ = 0;
    uint64_t next_quantum_ns_ = kMinimumQuantumNs;
    uint64_t last_success_ns_ = 0;
    double job_bps_ = 0;
    double weighted_bytes_ = 0;
    double weighted_busy_ns_ = 0;
    double tau_ns_ = 0;
    bool clock_started_ = false;
    bool initialized_ = false;
};

static_assert(sizeof(FlushServiceRateEstimator) <= 128,
              "flush service estimator must remain fixed scalar state");

}  // namespace axiom::detail
