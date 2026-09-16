#include "flush_service_rate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Estimator = axiom::detail::FlushServiceRateEstimator;
constexpr uint64_t kMillisecond = 1000000;
constexpr uint64_t kSecond = 1000000000;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

uint64_t Bps(long double bytes_per_ns) {
    const long double value = bytes_per_ns * 1000000000.0L;
    Require(std::isfinite(value) && value >= 0, "nonfinite analytic rate");
    return value >= static_cast<long double>(UINT64_MAX)
        ? UINT64_MAX : static_cast<uint64_t>(value);
}

// Independent interval oracle. Each Finish rebuilds its numerator from the
// ORIGINAL completed service intervals; it never advances A/D recursively.
// The denominator integrates the union (one contiguous busy epoch), not the
// sum of job durations. Test-only storage is deliberately not an estimator
// implementation and does not enter production memory accounting.
class Scenario {
public:
    void Begin(unsigned id, uint64_t now) {
        Require(live_.find(id) == live_.end(), "duplicate test job");
        if (live_.empty()) {
            epoch_start_ = now;
            completed_.clear();
            seeded_ = q_ != 0;
            seed_rate_ = rate_;
            if (seeded_) q_ = std::max(last_duration_, kMillisecond);
        }
        live_.emplace(id, Job{now, 0, 0, estimator_.Begin(now)});
        Require(estimator_.active_jobs() == live_.size(), "Begin active count");
    }

    Estimator::Sample Finish(unsigned id, uint64_t now, uint64_t bytes) {
        auto found = live_.find(id);
        Require(found != live_.end(), "unknown test job");
        Job job = found->second;
        Require(now >= job.begin, "backwards test clock");
        job.end = now;
        job.bytes = bytes;
        const uint64_t duration = now - job.begin;
        if (bytes != 0 && duration != 0) {
            if (q_ == 0) q_ = std::max(duration, kMillisecond);
            last_duration_ = duration;
            last_success_ = now;
            completed_.push_back(job);
        }
        if (q_ != 0) {
            const long double tau = static_cast<long double>(q_) / -std::log(7.0L / 8.0L);
            const long double elapsed = static_cast<long double>(now - epoch_start_);
            const long double denominator = seeded_ ? tau :
                tau * -std::expm1(-elapsed / tau);
            long double numerator = seeded_ ?
                seed_rate_ * tau * std::exp(-elapsed / tau) : 0;
            for (const Job& finished : completed_) {
                const long double service = static_cast<long double>(finished.end - finished.begin);
                const long double age = static_cast<long double>(now - finished.end);
                const long double rate = static_cast<long double>(finished.bytes) / service;
                numerator += rate * tau * -std::expm1(-service / tau) * std::exp(-age / tau);
            }
            rate_ = denominator > 0 ? numerator / denominator : 0;
        }
        const auto actual = estimator_.Finish(job.token, now, bytes);
        live_.erase(found);
        Require(estimator_.active_jobs() == live_.size(), "Finish active count");
        const uint64_t expected = Bps(rate_);
        const long double error = std::fabs(static_cast<long double>(actual.bps) - expected);
        // Permit only integer rounding / floating-point evaluation differences.
        if (error > std::max(2.0L, static_cast<long double>(expected) * 2e-12L)) {
            std::cerr << "rate mismatch now=" << now << " bytes=" << bytes
                      << " expected=" << expected << " actual=" << actual.bps << '\n';
            throw std::runtime_error("analytic interval rate differs");
        }
        if (q_ != 0)
            Require(actual.decay_period_ns == std::max(last_duration_, kMillisecond),
                    "latest successful service duration differs");
        Require(actual.last_success_ns == last_success_, "incorrect success timestamp");
        return actual;
    }

private:
    struct Job { uint64_t begin, end, bytes, token; };
    Estimator estimator_;
    std::map<unsigned, Job> live_;
    std::vector<Job> completed_;
    uint64_t epoch_start_ = 0;
    uint64_t q_ = 0;
    uint64_t last_duration_ = 0;
    uint64_t last_success_ = 0;
    bool seeded_ = false;
    long double seed_rate_ = 0;
    long double rate_ = 0;
};

void SerialAndIdle() {
    Scenario s;
    s.Begin(0, kSecond);
    const auto first = s.Finish(0, 2 * kSecond, 1000000);
    Require(first.bps >= 999999 && first.bps <= 1000000, "single service rate");
    // Arbitrarily long idle time is not charged as busy service. The prior
    // estimate reseeds continuously; it is not zeroed or diluted by the gap.
    s.Begin(1, 1000 * kSecond);
    const auto second = s.Finish(1, 1001 * kSecond, 1000000);
    Require(second.bps >= 999999 && second.bps <= 1000000, "idle reseed continuity");
    s.Begin(2, 1001 * kSecond);
    s.Finish(2, 1003 * kSecond, 8000000);
    s.Begin(3, 1003 * kSecond);
    // The smoothing oracle uses the preceding 2s job for this epoch's fixed
    // horizon; the published staleness period already follows this 1s job.
    Require(s.Finish(3, 1004 * kSecond, 1000000).decay_period_ns == kSecond,
            "staleness period did not follow latest successful duration");
}

void DynamicStalenessWithinFixedEpoch() {
    Scenario s;
    s.Begin(99, 0);  // keep the busy epoch open across every sample below
    s.Begin(0, 0);
    const auto first = s.Finish(0, 250 * kMillisecond, 1000000);
    Require(first.decay_period_ns == 250 * kMillisecond, "initial 250ms period");
    s.Begin(1, 250 * kMillisecond);
    const auto slower = s.Finish(1, 1050 * kMillisecond, 1000000);
    Require(slower.decay_period_ns == 800 * kMillisecond, "ongoing 800ms period");
    // This is the database's stale-period division: a 400ms silence after the
    // latest 800ms service is not evidence of even one missed service period.
    const uint64_t after_silence = slower.last_success_ns + 400 * kMillisecond;
    Require((after_silence - slower.last_success_ns) / slower.decay_period_ns == 0,
            "400ms silence incorrectly halves an 800ms service rate");
    s.Begin(2, 1050 * kMillisecond);
    const auto failed = s.Finish(2, 1100 * kMillisecond, 0);
    Require(failed.decay_period_ns == slower.decay_period_ns &&
            failed.last_success_ns == slower.last_success_ns,
            "failure changed the staleness period");
    s.Begin(3, 1100 * kMillisecond);
    const auto instantaneous = s.Finish(3, 1100 * kMillisecond, 1000000);
    Require(instantaneous.decay_period_ns == slower.decay_period_ns &&
            instantaneous.last_success_ns == slower.last_success_ns,
            "zero-duration completion changed the staleness period");
    s.Begin(4, 1100 * kMillisecond);
    Require(s.Finish(4, 1500 * kMillisecond, 1000000).decay_period_ns == 400 * kMillisecond,
            "staleness period did not follow 400ms success");
    s.Finish(99, 1600 * kMillisecond, 0);
    // Every Finish was independently checked with the SAME 250ms smoothing
    // quantum seeded by job 0; only Sample.decay_period_ns changes above.
}

void OverlapAndPermutation() {
    std::array<unsigned, 4> order{0, 1, 2, 3};
    uint64_t same_instant_rate = 0;
    do {
        Scenario s;
        for (unsigned i = 0; i < order.size(); ++i) s.Begin(i, kSecond);
        Estimator::Sample last{};
        for (unsigned i : order) last = s.Finish(i, 2 * kSecond, (i + 1) * 1000000);
        Require(last.bps >= 9999999 && last.bps <= 10000000,
                "simultaneous jobs were averaged rather than added");
        if (same_instant_rate == 0) same_instant_rate = last.bps;
        Require(std::fabs(static_cast<long double>(last.bps) - same_instant_rate) <= 2,
                "same-instant callback order changes rate beyond rounding");
    } while (std::next_permutation(order.begin(), order.end()));

    Scenario partial;
    partial.Begin(0, 0);
    partial.Begin(1, kSecond / 2);
    partial.Finish(0, kSecond, 1000000);
    partial.Begin(2, kSecond);
    partial.Finish(1, 2 * kSecond, 4500000);
    partial.Finish(2, 3 * kSecond, 2000000);

    // Unequal starts/durations and a same-time burst after bootstrap: the
    // frozen q and union denominator must not depend on callback permutation.
    order = {0, 1, 2, 3};
    uint64_t unequal_rate = 0;
    do {
        Scenario s;
        s.Begin(99, 0);
        s.Finish(99, kSecond, 1000000);
        for (unsigned i = 0; i < order.size(); ++i) s.Begin(i, (2 + i) * kSecond);
        Estimator::Sample last{};
        for (unsigned i : order) last = s.Finish(i, 8 * kSecond, (i + 1) * 1000000);
        if (unequal_rate == 0) unequal_rate = last.bps;
        Require(std::fabs(static_cast<long double>(last.bps) - unequal_rate) <= 2,
                "unequal-duration burst depends on callback order beyond rounding");
    } while (std::next_permutation(order.begin(), order.end()));
}

void StallsAndFailures() {
    Scenario failed_overlap;
    failed_overlap.Begin(0, 0);
    failed_overlap.Begin(1, kSecond);
    Require(failed_overlap.Finish(0, 3 * kSecond / 2, 0).bps == 0,
            "failure before first success gained credit");
    failed_overlap.Finish(1, 2 * kSecond, 1000000);

    Scenario s;
    s.Begin(0, 0);  // stalled sibling contributes union time, not phantom bytes
    s.Begin(1, 0);
    s.Finish(1, kSecond, 1000000);
    s.Begin(2, 2 * kSecond);
    s.Finish(2, 3 * kSecond, 1000000);
    const auto before = s.Finish(0, 10 * kSecond, 0);
    Require(before.last_success_ns == 3 * kSecond, "failure credited or restamped");
    s.Begin(3, 20 * kSecond);
    s.Begin(4, 20 * kSecond);
    s.Finish(3, 30 * kSecond, 0);
    const auto after = s.Finish(4, 40 * kSecond, 0);
    Require(after.bps < before.bps && after.last_success_ns == before.last_success_ns,
            "all-stalled/failing epoch gained service credit");

    Scenario empty;
    empty.Begin(0, 100);
    Require(empty.Finish(0, 100, UINT64_MAX).bps == 0, "zero-duration byte burst credited");
    empty.Begin(1, 200);
    Require(empty.Finish(1, 100000200, 0).bps == 0, "failed bootstrap credited");
    empty.Begin(2, kSecond);
    empty.Finish(2, 2 * kSecond, 1000000);
    empty.Begin(3, 3 * kSecond);
    const auto zero = empty.Finish(3, 3 * kSecond, 1234);
    Require(zero.last_success_ns == 2 * kSecond, "zero-duration reseed restamped");
}

void QuantumAndExtremeValues() {
    for (uint64_t duration : {uint64_t{1}, kMillisecond - 1, kMillisecond,
                              kMillisecond + 1, kSecond}) {
        Scenario s;
        s.Begin(0, 100);
        const auto sample = s.Finish(0, 100 + duration, 1000000);
        Require(sample.decay_period_ns == std::max(duration, kMillisecond),
                "one-millisecond quantum floor differs");
    }
    Scenario saturated;
    saturated.Begin(0, 0);
    Require(saturated.Finish(0, 1, UINT64_MAX).bps == UINT64_MAX,
            "extreme rate did not saturate");
    saturated.Begin(1, 2);
    saturated.Finish(1, UINT64_MAX, 1);

    Scenario near_clock_limit;
    near_clock_limit.Begin(0, UINT64_MAX - kSecond);
    near_clock_limit.Finish(0, UINT64_MAX, UINT64_MAX);

    Scenario long_service;
    long_service.Begin(0, 0);
    long_service.Finish(0, UINT64_MAX - 1, UINT64_MAX);
}

void ClockAndOwnershipErrors() {
    const auto rejects = [](auto operation) {
        try { operation(); }
        catch (const std::logic_error&) { return; }
        throw std::runtime_error("invalid clock/token accepted");
    };
    Estimator empty;
    rejects([&] { empty.Finish(0, 0, 1); });
    Estimator backwards;
    const uint64_t token = backwards.Begin(100);
    rejects([&] { backwards.Begin(99); });
    Require(backwards.active_jobs() == 1, "backwards Begin leaked active job");
    rejects([&] { backwards.Finish(UINT64_MAX, 101, 1); });
    Require(backwards.active_jobs() == 1, "invalid Finish consumed active job");
    backwards.Finish(token, 101, 1);
    backwards.Begin(102);
    rejects([&] { backwards.Finish(token, 103, 1); });
}

}  // namespace


// Per-job service rate versus the aggregate: under-supplied service (one job
// at a time, back to back) makes the aggregate equal the arrival rate while
// the per-job rate reports what one slot retires; the pacer multiplies the
// latter by the slots the memory bound grants. Saturation (four overlapping
// jobs, each twice as slow) must lower the per-job rate accordingly, and a
// failed job must not move it.
void JobRateUnderSupply() {
    Estimator estimator;
    constexpr uint64_t kMiB = 1u << 20;
    constexpr uint64_t kMs = 1000000;
    uint64_t now = 1'000'000'000;
    Estimator::Sample sample{};
    // Serial stream: 130 MiB per job, 185 ms each, no idle time.
    for (int i = 0; i < 24; ++i) {
        const uint64_t token = estimator.Begin(now);
        now += 185 * kMs;
        sample = estimator.Finish(token, now, 130 * kMiB);
    }
    const double serial_job = 130.0 * kMiB * 1e9 / (185.0 * kMs);
    Require(sample.job_bps > serial_job * 0.94 && sample.job_bps < serial_job * 1.06,
            "serial per-job rate must equal one job's bytes/duration");
    Require(sample.bps > serial_job * 0.90 && sample.bps < serial_job * 1.10,
            "serial aggregate must equal the arrival (= per-job) rate");
    Require(sample.job_bps * 4 > sample.bps * 3,
            "capacity with four slots must exceed the serial aggregate");
    // Failed job (zero bytes) leaves the per-job rate untouched.
    {
        const uint64_t token = estimator.Begin(now);
        now += 40 * kMs;
        const auto failed = estimator.Finish(token, now, 0);
        Require(failed.job_bps == sample.job_bps, "failed job must not move per-job rate");
    }
    // Saturated: four overlapping jobs, each taking twice as long.
    for (int round = 0; round < 12; ++round) {
        std::array<uint64_t, 4> tokens{};
        for (auto& t : tokens) t = estimator.Begin(now);
        now += 370 * kMs;
        for (auto t : tokens) sample = estimator.Finish(t, now, 130 * kMiB);
    }
    const double saturated_job = 130.0 * kMiB * 1e9 / (370.0 * kMs);
    Require(sample.job_bps > saturated_job * 0.90 && sample.job_bps < saturated_job * 1.12,
            "saturated per-job rate must halve");
    Require(sample.bps > saturated_job * 4 * 0.85 && sample.bps < saturated_job * 4 * 1.15,
            "saturated aggregate must be four jobs' worth");
    Require(sample.job_bps * 4 < sample.bps * 1.2,
            "capacity target must not exceed the saturated aggregate materially");
}

int main() {
    try {
        SerialAndIdle();
        DynamicStalenessWithinFixedEpoch();
        OverlapAndPermutation();
        StallsAndFailures();
        QuantumAndExtremeValues();
        ClockAndOwnershipErrors();
        JobRateUnderSupply();
    } catch (const std::exception& error) {
        std::cerr << "flush service rate test failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "flush aggregate service-rate analytic interval tests passed\n";
}
