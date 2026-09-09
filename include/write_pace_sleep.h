#pragma once

#include <algorithm>
#include <cstdint>

namespace axiom::detail {

// Each Put has ALREADY charged the shared pacing clock. Eliding a sleep
// carries that debt; it does not refund bytes, alter the rate or skip the
// pressure/memory gates. Coalescing amortizes timer/scheduler work over a
// quantum derived from the measured local sleep overhead, not a fixed rate.
// Four overheads bounds the timer's nominal overhead fraction to <=25% on
// a paid sleep. Relative to legacy compensation, the extra carried lead is
// at most three overheads (plus the same concurrently reserved write slots),
// unless the caller explicitly configures a larger minimum interval.
// A deadline after the quantum still pays its full compensated deficit.
inline uint64_t CompensatedPaceSleepNs(uint64_t deficit_ns,
                                      uint64_t overhead_ns,
                                      bool coalesce,
                                      uint64_t configured_min_ns = 0) noexcept {
    if (deficit_ns <= overhead_ns) return 0;
    if (coalesce) {
        const uint64_t quantum = overhead_ns > UINT64_MAX / 4u
            ? UINT64_MAX : overhead_ns * 4u;
        if (deficit_ns < std::max(quantum, configured_min_ns)) return 0;
    }
    return deficit_ns - overhead_ns;
}

}  // namespace axiom::detail
