#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace axiom {
// Caller-serialized issue accounting, not outstanding-buffer accounting.
// nullopt means unrestricted; an explicit ZERO rate means wait. Completion
// does not refund issued bytes. Idle time can bank at most2ms of traffic.
// One wide request may overdraw that allowance and pays its full size before
// another request is eligible. No queue, allocation, thread or per-key state.
class CompactionBytePacer {
public:
    static constexpr uint64_t kBurstNs = 2000000;
    void SetLimit(std::optional<double> bytes_per_second, uint64_t now) {
        if (bytes_per_second && (!std::isfinite(*bytes_per_second) || *bytes_per_second < 0))
            throw std::invalid_argument("invalid compaction byte rate");
        Refill(now);
        const bool was_unlimited = !rate_;
        rate_ = bytes_per_second;
        if (!rate_) balance_ = 0;
        else balance_ = was_unlimited ? Burst() : std::min(balance_, Burst());
    }
    uint64_t WaitNs(uint64_t now, uint64_t maximum) {
        Refill(now);
        if (!rate_) return 0;
        if (*rate_ == 0) return maximum;
        if (balance_ >= 0) return 0;
        return static_cast<uint64_t>(std::min(std::ceil(-balance_ * 1e9L / *rate_),
                                             static_cast<long double>(maximum)));
    }
    void Admit(uint64_t bytes, uint64_t now) {
        Refill(now);
        if (!rate_) return;
        if (*rate_ == 0 || balance_ < 0)
            throw std::logic_error("compaction admitted ahead of byte schedule");
        balance_ -= bytes;
    }
private:
    long double Burst() const {
        return rate_ ? *rate_ * static_cast<long double>(kBurstNs) / 1e9L : 0;
    }
    void Refill(uint64_t now) {
        if (now < last_ns_) throw std::logic_error("compaction pacing clock reversed");
        if (rate_) balance_ = std::min(Burst(), balance_ +
            *rate_ * static_cast<long double>(now - last_ns_) / 1e9L);
        last_ns_ = now;
    }
    std::optional<double> rate_;
    long double balance_ = 0;
    uint64_t last_ns_ = 0;
};
} // namespace axiom
