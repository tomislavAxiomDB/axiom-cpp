#include "io_account.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

namespace {

template <typename ServiceTime>
axiom::IoScheduler::Stats Exercise(size_t workers, size_t operations,
                                   ServiceTime service_time) {
    // Eight completions per point makes the state machine deterministic while
    // keeping this structural test short. Production uses 256.
    axiom::IoScheduler scheduler(/*fixed_depth=*/0,
                                 /*depth_sample_target=*/8);
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (size_t worker = 0; worker < workers; ++worker) {
        threads.emplace_back([&, worker] {
            (void)worker;
            for (size_t i = 0; i < operations; ++i) {
                const auto ticket = scheduler.Acquire(
                    axiom::IoAccount::kGetRead, 4096);
                // Keep enough simultaneous claims alive for the controller to
                // observe each probed depth. The synthetic service value, not
                // host scheduler timing, defines the completion-rate curve.
                std::this_thread::sleep_for(std::chrono::microseconds(10));
                scheduler.Complete(ticket, service_time(ticket.issue_depth),
                                   4096);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    return scheduler.GetStats();
}

}  // namespace

int main() {
    const auto growing = Exercise(
        /*workers=*/24, /*operations=*/400,
        [](uint32_t) { return uint64_t{1000000}; });
    if (!growing.adaptive || growing.productive_depth < 12 ||
        growing.depth_explorations < 8 || growing.inflight != 0) {
        std::cerr << "adaptive scheduler did not learn beyond its startup depth: "
                  << "productive=" << growing.productive_depth
                  << " trial=" << growing.exploration_depth
                  << " explorations=" << growing.depth_explorations << '\n';
        return 1;
    }

    const auto peaked = Exercise(
        /*workers=*/12, /*operations=*/800,
        [](uint32_t depth) {
            if (depth <= 4) return uint64_t{1000000};
            return uint64_t{1000000} * depth * depth / 4;
        });
    if (!peaked.adaptive || peaked.productive_depth != 4 ||
        peaked.slots != 4 || peaked.exploration_depth != 0 ||
        peaked.inflight != 0) {
        std::cerr << "adaptive scheduler did not roll back a slower depth: "
                  << "slots=" << peaked.slots
                  << " productive=" << peaked.productive_depth
                  << " trial=" << peaked.exploration_depth << '\n';
        return 1;
    }

    std::cout << "adaptive I/O depth test passed\n";
    return 0;
}
