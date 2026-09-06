// IoScheduler::Mode (AXIOM_IO_SCHED_MODE): request-weighted issue depth and
// the admission bypass.
//
//   units  a ticket occupies `requests` depth units; a ticket wider than the
//          whole limit is still admitted on an idle device; the adaptive
//          controller learns past its startup depth when every operation is
//          wide (the sampling rule must fire for grants that cross the
//          sampled depth rather than land exactly on it).
//   off    Acquire returns an invalid ticket, never blocks, records no grants.
//   ops    unchanged: a wide ticket is one unit (the pre-2026-09-06 behaviour).
#include "io_account.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

namespace {

using axiom::IoAccount;
using axiom::IoScheduler;

bool UnitsFixedDepth() {
    IoScheduler s(/*fixed_depth=*/4, 256, IoScheduler::Mode::kUnits);
    const auto wide = s.Acquire(IoAccount::kScanRead, 3 * 4096, /*requests=*/3);
    const auto one = s.Acquire(IoAccount::kGetRead, 4096, 1);
    if (!wide.valid || !one.valid || wide.depth_weight != 3 || one.depth_weight != 1) {
        std::cerr << "units: first two tickets not admitted as expected\n";
        return false;
    }
    std::atomic<bool> third_granted{false};
    std::thread third([&] {
        const auto t = s.Acquire(IoAccount::kGetRead, 4096, 1);
        third_granted.store(true, std::memory_order_release);
        s.Complete(t, 100000, 4096);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (third_granted.load(std::memory_order_acquire)) {
        std::cerr << "units: depth 4 admitted 3+1+1 requests\n";
        s.Complete(wide, 100000, 3 * 4096);
        s.Complete(one, 100000, 4096);
        third.join();
        return false;
    }
    s.Complete(one, 100000, 4096);   // frees one unit: the third fits now
    third.join();
    s.Complete(wide, 100000, 3 * 4096);
    // Wider than the limit on an idle device: admitted, not deadlocked.
    const auto huge = s.Acquire(IoAccount::kScanRead, 16 * 4096, 16);
    if (!huge.valid || huge.depth_weight != 16) {
        std::cerr << "units: 16-request ticket refused on an idle device\n";
        return false;
    }
    s.Complete(huge, 100000, 16 * 4096);
    const auto st = s.GetStats();
    if (st.inflight != 0 || st.mode != IoScheduler::Mode::kUnits ||
        st.classes[IoAccount::kScanRead].grants != 2 ||
        st.classes[IoAccount::kGetRead].grants != 2) {
        std::cerr << "units: stats wrong inflight=" << st.inflight << '\n';
        return false;
    }
    return true;
}

bool OpsIgnoresWidth() {
    IoScheduler s(/*fixed_depth=*/2, 256, IoScheduler::Mode::kOps);
    const auto a = s.Acquire(IoAccount::kScanRead, 8 * 4096, 8);
    const auto b = s.Acquire(IoAccount::kScanRead, 8 * 4096, 8);
    if (!a.valid || !b.valid || a.depth_weight != 1 || b.depth_weight != 1) {
        std::cerr << "ops: wide tickets must weigh one\n";
        return false;
    }
    s.Complete(a, 100000, 8 * 4096);
    s.Complete(b, 100000, 8 * 4096);
    return s.GetStats().inflight == 0;
}

bool OffNeverBlocks() {
    IoScheduler s(/*fixed_depth=*/1, 256, IoScheduler::Mode::kOff);
    std::vector<IoScheduler::Ticket> held;
    for (int i = 0; i < 64; ++i) held.push_back(s.Acquire(IoAccount::kGetRead, 4096, 1));
    for (const auto& t : held) if (t.valid) { std::cerr << "off: ticket valid\n"; return false; }
    for (const auto& t : held) s.Complete(t, 100000, 4096);
    const auto st = s.GetStats();
    if (st.mode != IoScheduler::Mode::kOff || st.inflight != 0 ||
        st.classes[IoAccount::kGetRead].grants != 0) {
        std::cerr << "off: recorded grants\n";
        return false;
    }
    return true;
}

// Every operation is 6 requests wide; service time is flat with depth, so a
// deeper queue moves more units per unit time and the controller must climb.
bool UnitsAdaptiveLearns() {
    IoScheduler s(/*fixed_depth=*/0, /*depth_sample_target=*/8, IoScheduler::Mode::kUnits);
    // Signed: an unsigned countdown wraps when several workers cross zero
    // together and one of them then never stops (livelocked the first run).
    std::atomic<int64_t> remaining{4000};
    std::vector<std::thread> workers;
    for (int w = 0; w < 8; ++w) {
        workers.emplace_back([&] {
            while (remaining.fetch_sub(1, std::memory_order_relaxed) > 0) {
                const auto t = s.Acquire(IoAccount::kScanRead, 6 * 4096, 6);
                s.Complete(t, 1000000, 6 * 4096);   // 1 ms, independent of depth
            }
        });
    }
    for (auto& w : workers) w.join();
    const auto st = s.GetStats();
    if (!st.adaptive || st.productive_depth < 12 || st.depth_explorations < 3 ||
        st.inflight != 0) {
        std::cerr << "units: adaptive controller did not learn with wide tickets:"
                  << " productive=" << st.productive_depth
                  << " explorations=" << st.depth_explorations
                  << " inflight=" << st.inflight << '\n';
        return false;
    }
    std::cout << "units adaptive: productive_depth=" << st.productive_depth
              << " explorations=" << st.depth_explorations << '\n';
    return true;
}

}  // namespace

int main() {
    if (!UnitsFixedDepth()) return 1;
    if (!OpsIgnoresWidth()) return 1;
    if (!OffNeverBlocks()) return 1;
    if (!UnitsAdaptiveLearns()) return 1;
    if (std::getenv("AXIOM_IO_SCHED_MODE") == nullptr &&
        IoScheduler::ModeFromEnv() != IoScheduler::Mode::kLatency) {
        std::cerr << "default mode must be latency\n";
        return 1;
    }
    std::cout << "I/O scheduler units/off mode test passed\n";
    return 0;
}
