#include "write_pace_sleep.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <queue>
#include <vector>

namespace {
struct Result { uint64_t sleeps = 0, elapsed = 0, peak_debt = 0; };

Result Simulate(size_t writers, uint64_t overhead, bool coalesce) {
    constexpr uint64_t cost = 700, cpu = 2000, puts = 200000;
    std::priority_queue<uint64_t, std::vector<uint64_t>, std::greater<uint64_t>> ready;
    for (size_t i = 0; i < writers; ++i) ready.push(0);
    uint64_t clock = 0;
    Result result;
    for (uint64_t i = 0; i < puts; ++i) {
        const uint64_t now = ready.top(); ready.pop();
        clock = std::max(clock, now);
        const uint64_t slot = clock;
        clock += cost;  // Every write is charged, including every elided sleep.
        const uint64_t deficit = slot - now;
        const uint64_t sleep = axiom::detail::CompensatedPaceSleepNs(
            deficit, overhead, coalesce);
        const uint64_t finished = now + cpu + (sleep ? sleep + overhead : 0);
        ready.push(finished);
        result.sleeps += sleep != 0;
        result.elapsed = std::max(result.elapsed, finished);
        result.peak_debt = std::max(result.peak_debt, clock - now);
        const uint64_t quantum = (coalesce ? 4 : 1) * overhead;
        if (clock - now > quantum + writers * cost) {
            std::cerr << "pacing lead exceeded bounded quantum plus writer slots\n";
            std::exit(1);
        }
    }
    return result;
}
}

int main() {
    using axiom::detail::CompensatedPaceSleepNs;
    const std::array<uint64_t, 8> overheads{0, 1, 100, 55105,
        UINT64_MAX / 4, UINT64_MAX / 4 + 1, UINT64_MAX - 1, UINT64_MAX};
    for (uint64_t overhead : overheads) {
        for (uint64_t deficit : {uint64_t{0}, uint64_t{1}, uint64_t{100},
                                 uint64_t{55105}, uint64_t{220420}, UINT64_MAX}) {
            const uint64_t old = deficit > overhead ? deficit - overhead : 0;
            if (CompensatedPaceSleepNs(deficit, overhead, false, UINT64_MAX) != old)
                return 1; // Disabled path preserves historical compensation.
            const uint64_t actual = CompensatedPaceSleepNs(deficit, overhead, true);
            if (actual != 0 && actual != old) return 1;
            const uint64_t quantum = overhead > UINT64_MAX / 4
                ? UINT64_MAX : overhead * 4;
            if (actual != 0 && deficit < quantum) return 1;
        }
    }
    if (CompensatedPaceSleepNs(220419, 55105, true) != 0 ||
        CompensatedPaceSleepNs(220420, 55105, true) != 165315 ||
        CompensatedPaceSleepNs(300000, 55105, true, 400000) != 0 ||
        CompensatedPaceSleepNs(400000, 55105, true, 400000) != 344895)
        return 1;

    for (size_t writers : {size_t{8}, size_t{32}, size_t{96}}) {
        const auto legacy = Simulate(writers, 55105, false);
        const auto coalesced = Simulate(writers, 55105, true);
        if (coalesced.sleeps >= legacy.sleeps ||
            coalesced.elapsed > legacy.elapsed + 4 * 55105 ||
            legacy.elapsed > coalesced.elapsed + 4 * 55105)
            return 1;
        std::cout << "writers=" << writers << " legacy_sleeps=" << legacy.sleeps
                  << " coalesced_sleeps=" << coalesced.sleeps
                  << " legacy_ns=" << legacy.elapsed
                  << " coalesced_ns=" << coalesced.elapsed
                  << " bounded_debt_ns=" << coalesced.peak_debt << '\n';
    }
    std::cout << "write pacing sleep/debt tests passed\n";
}
