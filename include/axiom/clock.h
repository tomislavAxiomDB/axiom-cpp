#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

namespace axiom {
// UTC microseconds since the Unix epoch. Implementations must be thread safe
// and nonthrowing; a supplied clock must use the same epoch across reopen.
class Clock {
public:
    virtual ~Clock() = default;
    virtual uint64_t NowMicros() const noexcept = 0;
};
inline uint64_t ClockMicros(const std::shared_ptr<const Clock>& clock) noexcept {
    if (clock) return clock->NowMicros();
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return now < 0 ? 0 : static_cast<uint64_t>(now);
}
} // namespace axiom
