#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>

namespace axiom {

// Optional foreground pacing while scans and compaction coexist. The caller
// reserves ONE entire read wave, sleeps once for the returned delay, then
// submits it. No mutex, allocated queue, per-page permit, or device operation
// lives here. Point reads and merge-inactive scans are unaffected.
//
// Reservations must not be canceled/retried or made speculatively: each caller
// may have only one unissued wave. With C callers and at most R requests per
// wave, queued virtual time is bounded by C*ceil(R*1e9/kMinRate) nanoseconds,
// apart from OS scheduling delays. For 96 callers and 11 requests, that is
// 42.24ms at the minimum rate. A hard truncation of the virtual clock would
// overlap reservations and silently defeat the rate limit, so this class
// preserves slots across feedback changes and activity episodes instead.
class ScanMergeAdmission {
public:
    static constexpr uint64_t kInitialRate = 100000;
    static constexpr uint64_t kMinRate = 25000;
    static constexpr uint64_t kMaxRate = 1000000;
    static constexpr uint64_t kRecentActivityNs = 1000000000;
    static constexpr uint64_t kDecreaseIntervalNs = 100000000;
    static constexpr uint64_t kIncreaseIntervalNs = 200000000;
    static constexpr uint64_t kRecoveryHoldoffNs = 500000000;
    static constexpr uint64_t kSlowWriteNs = 20000000;
    static constexpr uint64_t kFastWriteNs = 5000000;
    static constexpr uint32_t kFastCompletions = 8;

    struct Stats {
        uint64_t rate_requests_per_sec = kInitialRate;
        uint64_t limited_requests = 0;
        uint64_t reserved_wait_ns = 0;
        uint64_t adjustments = 0;
        uint64_t rate_increases = 0;
        uint64_t rate_decreases = 0;
        uint64_t active_episodes = 0;
        uint64_t clock_saturations = 0;
    };

    explicit ScanMergeAdmission(bool enabled = false) noexcept : enabled_(enabled) {}

    bool enabled() const noexcept { return enabled_; }

    void ObserveWrite(uint64_t elapsed_ns, uint64_t now_ns) noexcept {
        if (!enabled_) return;
        const uint64_t activity = last_activity_ns_.load(std::memory_order_relaxed);
        if (activity == 0 || Elapsed(now_ns, activity) > kRecentActivityNs) return;

        if (elapsed_ns > kSlowWriteNs) {
            fast_completions_.store(0, std::memory_order_relaxed);
            if (!ClaimAdjustment(now_ns, kDecreaseIntervalNs)) return;
            last_decrease_ns_.store(std::max<uint64_t>(now_ns, 1),
                                    std::memory_order_relaxed);
            ChangeRate(false);
        } else if (elapsed_ns < kFastWriteNs) {
            // Saturating sample count: a busy write stream cannot wrap it
            // while waiting for the next adjustment interval.
            uint32_t prior = fast_completions_.load(std::memory_order_relaxed);
            while (prior < kFastCompletions &&
                   !fast_completions_.compare_exchange_weak(
                       prior, prior + 1, std::memory_order_relaxed)) {}
            const uint64_t decrease = last_decrease_ns_.load(std::memory_order_relaxed);
            // Completion bursts from already-issued writes must not instantly
            // undo a decrease. Even a slow sample at the minimum rate extends
            // this holdoff when it claims the normal decrease interval.
            if (decrease != 0 && Elapsed(now_ns, decrease) < kRecoveryHoldoffNs)
                return;
            if (prior + (prior < kFastCompletions ? 1u : 0u) < kFastCompletions ||
                !ClaimAdjustment(now_ns, kIncreaseIntervalNs)) return;
            fast_completions_.store(0, std::memory_order_relaxed);
            ChangeRate(true);
        } else {
            // The neutral band is not evidence of consistently cheap writes.
            fast_completions_.store(0, std::memory_order_relaxed);
        }
    }

    uint64_t ReserveReadDelayNs(uint32_t requests, bool merge_active,
                                uint64_t now_ns) noexcept {
        if (!enabled_) return 0;
        if (!merge_active) {
            last_activity_ns_.store(0, std::memory_order_relaxed);
            return 0;
        }
        if (requests == 0) return 0;

        // Zero denotes inactivity; synthetic time zero is represented by one.
        // Older concurrent timestamps cannot move the activity frontier back.
        const uint64_t stamp = std::max<uint64_t>(now_ns, 1);
        uint64_t previous = last_activity_ns_.load(std::memory_order_relaxed);
        while (previous < stamp &&
               !last_activity_ns_.compare_exchange_weak(
                   previous, stamp, std::memory_order_relaxed)) {}
        if (previous == 0 || Elapsed(stamp, previous) > kRecentActivityNs) {
            rate_.store(kInitialRate, std::memory_order_relaxed);
            AdvanceClock(last_adjustment_ns_, stamp);
            fast_completions_.store(0, std::memory_order_relaxed);
            active_episodes_.fetch_add(1, std::memory_order_relaxed);
        }

        const uint64_t rate = rate_.load(std::memory_order_relaxed);
        // uint32_t requests times 1e9, including rounding, fits uint64_t.
        const uint64_t duration =
            (static_cast<uint64_t>(requests) * 1000000000ULL + rate - 1) / rate;
        uint64_t prior_end = next_reservation_ns_.load(std::memory_order_relaxed);
        uint64_t end = 0;
        bool saturated = false;
        do {
            const uint64_t begin = std::max(now_ns, prior_end);
            saturated = duration > std::numeric_limits<uint64_t>::max() - begin;
            end = saturated ? std::numeric_limits<uint64_t>::max() : begin + duration;
        } while (!next_reservation_ns_.compare_exchange_weak(
            prior_end, end, std::memory_order_relaxed));
        if (saturated) clock_saturations_.fetch_add(1, std::memory_order_relaxed);
        const uint64_t delay = end - now_ns;
        limited_requests_.fetch_add(requests, std::memory_order_relaxed);
        AddSaturating(reserved_wait_ns_, delay);
        return delay;
    }

    Stats GetStats() const noexcept {
        Stats result;
        result.rate_requests_per_sec = rate_.load(std::memory_order_relaxed);
        result.limited_requests = limited_requests_.load(std::memory_order_relaxed);
        result.reserved_wait_ns = reserved_wait_ns_.load(std::memory_order_relaxed);
        result.adjustments = adjustments_.load(std::memory_order_relaxed);
        result.rate_increases = rate_increases_.load(std::memory_order_relaxed);
        result.rate_decreases = rate_decreases_.load(std::memory_order_relaxed);
        result.active_episodes = active_episodes_.load(std::memory_order_relaxed);
        result.clock_saturations = clock_saturations_.load(std::memory_order_relaxed);
        return result;
    }

private:
    static uint64_t Elapsed(uint64_t now, uint64_t then) noexcept {
        return now >= then ? now - then : 0;
    }

    bool ClaimAdjustment(uint64_t now_ns, uint64_t interval) noexcept {
        uint64_t previous = last_adjustment_ns_.load(std::memory_order_relaxed);
        while (now_ns >= previous && now_ns - previous >= interval) {
            if (last_adjustment_ns_.compare_exchange_weak(
                    previous, now_ns, std::memory_order_relaxed)) return true;
        }
        return false;
    }

    void ChangeRate(bool increase) noexcept {
        uint64_t previous = rate_.load(std::memory_order_relaxed);
        uint64_t next = 0;
        do {
            next = increase
                ? std::min(kMaxRate, previous + std::max<uint64_t>(1000, previous / 16))
                : std::max(kMinRate, previous / 2);
            if (next == previous) return;
        } while (!rate_.compare_exchange_weak(previous, next, std::memory_order_relaxed));
        adjustments_.fetch_add(1, std::memory_order_relaxed);
        (increase ? rate_increases_ : rate_decreases_).fetch_add(
            1, std::memory_order_relaxed);
    }

    static void AddSaturating(std::atomic<uint64_t>& counter, uint64_t amount) noexcept {
        uint64_t prior = counter.load(std::memory_order_relaxed);
        uint64_t next = 0;
        do {
            next = amount > std::numeric_limits<uint64_t>::max() - prior
                ? std::numeric_limits<uint64_t>::max() : prior + amount;
        } while (!counter.compare_exchange_weak(prior, next, std::memory_order_relaxed));
    }

    static void AdvanceClock(std::atomic<uint64_t>& clock, uint64_t stamp) noexcept {
        uint64_t prior = clock.load(std::memory_order_relaxed);
        while (prior < stamp && !clock.compare_exchange_weak(
                   prior, stamp, std::memory_order_relaxed)) {}
    }

    const bool enabled_;
    std::atomic<uint64_t> rate_{kInitialRate};
    std::atomic<uint64_t> last_activity_ns_{0};
    std::atomic<uint64_t> last_adjustment_ns_{0};
    std::atomic<uint64_t> last_decrease_ns_{0};
    std::atomic<uint64_t> next_reservation_ns_{0};
    std::atomic<uint32_t> fast_completions_{0};
    std::atomic<uint64_t> limited_requests_{0};
    std::atomic<uint64_t> reserved_wait_ns_{0};
    std::atomic<uint64_t> adjustments_{0};
    std::atomic<uint64_t> rate_increases_{0};
    std::atomic<uint64_t> rate_decreases_{0};
    std::atomic<uint64_t> active_episodes_{0};
    std::atomic<uint64_t> clock_saturations_{0};
};

}  // namespace axiom
