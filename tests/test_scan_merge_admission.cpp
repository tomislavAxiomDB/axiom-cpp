#include "scan_merge_admission.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

namespace {

using Gate = axiom::ScanMergeAdmission;
constexpr uint64_t kMs = 1000000;
constexpr uint64_t kSecond = 1000 * kMs;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << __func__ << ':' << __LINE__ << ": " #condition "\n"; \
        return false; \
    } \
} while (false)

bool BypassAndActivity() {
    Gate disabled;
    CHECK(!disabled.enabled());
    CHECK(disabled.ReserveReadDelayNs(10, true, kSecond) == 0);
    disabled.ObserveWrite(100 * kMs, kSecond + 200 * kMs);
    CHECK(disabled.GetStats().limited_requests == 0);
    CHECK(disabled.GetStats().adjustments == 0);

    Gate gate(true);
    CHECK(gate.enabled());
    gate.ObserveWrite(100 * kMs, kSecond);  // Load: no foreground scan wave.
    CHECK(gate.GetStats().adjustments == 0);
    CHECK(gate.ReserveReadDelayNs(10, false, kSecond) == 0);
    CHECK(gate.ReserveReadDelayNs(0, true, kSecond) == 0);
    CHECK(gate.GetStats().active_episodes == 0);

    CHECK(gate.ReserveReadDelayNs(10, true, 2 * kSecond) == 100000);
    gate.ObserveWrite(100 * kMs, 2 * kSecond + 100 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == 50000);
    CHECK(gate.ReserveReadDelayNs(10, false, 2 * kSecond + 110 * kMs) == 0);
    gate.ObserveWrite(100 * kMs, 2 * kSecond + 300 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == 50000);

    gate.ReserveReadDelayNs(1, true, 3 * kSecond);
    CHECK(gate.GetStats().active_episodes == 2);
    CHECK(gate.GetStats().rate_requests_per_sec == Gate::kInitialRate);
    gate.ObserveWrite(100 * kMs, 3 * kSecond + Gate::kRecentActivityNs + 1);
    CHECK(gate.GetStats().rate_requests_per_sec == Gate::kInitialRate);
    gate.ReserveReadDelayNs(1, true, 5 * kSecond);
    CHECK(gate.GetStats().active_episodes == 3);
    CHECK(gate.GetStats().limited_requests == 12);
    return true;
}

bool FeedbackPolicy() {
    Gate gate(true);
    const uint64_t begin = kSecond;
    gate.ReserveReadDelayNs(1, true, begin);
    gate.ObserveWrite(Gate::kSlowWriteNs + 1, begin + 99 * kMs);
    CHECK(gate.GetStats().adjustments == 0);
    gate.ObserveWrite(Gate::kSlowWriteNs + 1, begin + 100 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == 50000);
    for (unsigned i = 0; i < 50; ++i)
        gate.ObserveWrite(Gate::kSlowWriteNs + 1, begin + 150 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == 50000);
    gate.ObserveWrite(Gate::kSlowWriteNs + 1, begin + 200 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == Gate::kMinRate);
    gate.ObserveWrite(Gate::kSlowWriteNs + 1, begin + 300 * kMs);
    CHECK(gate.GetStats().rate_decreases == 2);

    for (uint32_t i = 0; i < 100; ++i)
        gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 799 * kMs);
    CHECK(gate.GetStats().rate_increases == 0);  // Post-decrease holdoff.
    gate.ObserveWrite(Gate::kFastWriteNs, begin + 799 * kMs);  // Reset streak.
    gate.ReserveReadDelayNs(1, true, begin + 800 * kMs);

    // Neither neutral latency nor a handful of fast writes raises the rate.
    for (uint32_t i = 0; i + 1 < Gate::kFastCompletions; ++i)
        gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 800 * kMs);
    CHECK(gate.GetStats().rate_increases == 0);
    gate.ObserveWrite(Gate::kFastWriteNs, begin + 800 * kMs);
    gate.ObserveWrite(Gate::kSlowWriteNs, begin + 800 * kMs);
    for (uint32_t i = 0; i + 1 < Gate::kFastCompletions; ++i)
        gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 800 * kMs);
    CHECK(gate.GetStats().rate_increases == 0);
    gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 800 * kMs);
    CHECK(gate.GetStats().rate_requests_per_sec == 26562);
    for (uint32_t i = 0; i < 100; ++i)
        gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 999 * kMs);
    CHECK(gate.GetStats().rate_increases == 1);
    gate.ObserveWrite(Gate::kFastWriteNs - 1, begin + 1000 * kMs);
    CHECK(gate.GetStats().rate_increases == 2);

    // Refresh actual scan/merge activity while testing the full bounded ramp.
    uint64_t now = begin + 1000 * kMs;
    for (unsigned step = 0; step < 150; ++step) {
        now += Gate::kIncreaseIntervalNs;
        gate.ReserveReadDelayNs(1, true, now);
        for (uint32_t i = 0; i < Gate::kFastCompletions; ++i)
            gate.ObserveWrite(Gate::kFastWriteNs - 1, now);
        CHECK(gate.GetStats().rate_requests_per_sec <= Gate::kMaxRate);
    }
    const auto stats = gate.GetStats();
    CHECK(stats.rate_requests_per_sec == Gate::kMaxRate);
    CHECK(stats.adjustments == stats.rate_increases + stats.rate_decreases);
    CHECK(stats.active_episodes == 1);
    return true;
}

bool ConcurrentReservations() {
    Gate gate(true);
    constexpr size_t kThreads = 8;
    constexpr size_t kWaves = 64;
    constexpr uint64_t kNow = 7 * kSecond;
    struct Slot { uint64_t begin; uint64_t end; uint32_t requests; };
    std::vector<Slot> slots(kThreads * kWaves);
    std::vector<std::thread> workers;
    std::atomic<bool> go{false};
    for (size_t thread = 0; thread < kThreads; ++thread) {
        workers.emplace_back([&, thread] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (size_t wave = 0; wave < kWaves; ++wave) {
                const uint32_t requests = static_cast<uint32_t>(1 + (thread + wave) % 5);
                const uint64_t duration = requests * uint64_t{10000};
                const uint64_t delay = gate.ReserveReadDelayNs(requests, true, kNow);
                slots[thread * kWaves + wave] = {kNow + delay - duration,
                                                kNow + delay, requests};
            }
        });
    }
    go.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    std::sort(slots.begin(), slots.end(),
              [](const Slot& a, const Slot& b) { return a.begin < b.begin; });
    uint64_t last = kNow;
    uint64_t total_requests = 0;
    uint64_t total_wait = 0;
    for (const auto& slot : slots) {
        CHECK(slot.begin == last);  // No overlap, duplicate grant, or lost slot.
        CHECK(slot.end > slot.begin);
        last = slot.end;
        total_requests += slot.requests;
        total_wait += slot.end - kNow;
    }
    const auto stats = gate.GetStats();
    CHECK(last - kNow == total_requests * 10000);
    CHECK(last - kNow <= kThreads * kWaves * 5 * 10000);
    CHECK(stats.limited_requests == total_requests);
    CHECK(stats.reserved_wait_ns == total_wait);
    CHECK(stats.active_episodes == 1);
    CHECK(stats.clock_saturations == 0);

    // Concurrent slow completions can claim only one decrease per interval.
    workers.clear();
    for (size_t thread = 0; thread < kThreads; ++thread)
        workers.emplace_back([&] { gate.ObserveWrite(30 * kMs, kNow + 100 * kMs); });
    for (auto& worker : workers) worker.join();
    CHECK(gate.GetStats().rate_requests_per_sec == 50000);
    CHECK(gate.GetStats().rate_decreases == 1);
    return true;
}

bool ArithmeticAndReservationLifetime() {
    Gate gate(true);
    CHECK(gate.ReserveReadDelayNs(1, true, 0) == 10000);
    const uint64_t maximum_requests = std::numeric_limits<uint32_t>::max();
    const uint64_t duration = maximum_requests * uint64_t{10000};
    const uint64_t first = gate.ReserveReadDelayNs(
        std::numeric_limits<uint32_t>::max(), true, 0);
    CHECK(first == 10000 + duration);
    CHECK(gate.ReserveReadDelayNs(1, false, 0) == 0);
    const uint64_t second = gate.ReserveReadDelayNs(1, true, 0);
    CHECK(second == first + 10000);  // Episode reset cannot erase booked slots.
    CHECK(gate.GetStats().active_episodes == 2);

    Gate horizon(true);
    const uint64_t now = std::numeric_limits<uint64_t>::max() - 3;
    CHECK(horizon.ReserveReadDelayNs(std::numeric_limits<uint32_t>::max(), true, now) == 3);
    CHECK(horizon.ReserveReadDelayNs(1, true, now + 1) == 2);
    CHECK(horizon.GetStats().clock_saturations == 2);
    CHECK(horizon.GetStats().reserved_wait_ns == 5);
    horizon.ObserveWrite(std::numeric_limits<uint64_t>::max(), now - 1);
    CHECK(horizon.GetStats().adjustments == 0);  // No elapsed-time underflow.
    return true;
}

}  // namespace

int main() {
    if (!BypassAndActivity() || !FeedbackPolicy() || !ConcurrentReservations() ||
        !ArithmeticAndReservationLifetime()) return 1;
    std::cout << "scan/merge admission policy and reservation invariants passed\n";
    return 0;
}
