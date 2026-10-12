#include "concurrent_read_phase.h"
#include <condition_variable>
#include <mutex>

int main() {
    constexpr size_t callers = 96;
    std::mutex mutex;
    std::condition_variable cv;
    size_t entered = 0;
    std::array<std::atomic<unsigned>, 217> visits{};
    auto result = ConcurrentReadPhase("concurrency-fixture", callers, visits.size(), 0, [&](size_t caller) {
        return [&, caller](uint64_t ordinal, Latency& latency) {
            if (ordinal == caller) {
                std::unique_lock lock(mutex);
                ++entered; cv.notify_all();
                Require(cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered == callers; }),
                        "96 independent calls did not reach execution together");
            }
            Require(ordinal < visits.size() && visits[ordinal].fetch_add(1) == 0, "duplicate query ordinal");
            latency.Add(1); return uint64_t{3};
        };
    });
    Require(entered == callers && result.latency.count == visits.size() && result.keys == visits.size() * 3,
            "aggregate count mismatch");
    for (const auto& count : visits) Require(count.load() == 1, "query skipped");
    result = ConcurrentReadPhase("duration-fixture", 4, 17, 100000000, [](size_t) {
        return [](uint64_t, Latency& latency) { latency.Add(1); return uint64_t{1}; };
    });
    Require(result.seconds >= .1 && result.latency.count > 17, "duration did not extend workload");
    bool caught = false;
    try {
        ConcurrentReadPhase("factory-error", 4, 17, 0, [](size_t caller) {
            Require(caller != 0, "expected setup error");
            return [](uint64_t, Latency& latency) { latency.Add(1); return uint64_t{1}; };
        });
    } catch (const std::runtime_error&) { caught = true; }
    Require(caught, "setup failure was lost");
    caught = false;
    try {
        ConcurrentReadPhase("call-error", 4, 17, 0, [](size_t) {
            return [](uint64_t, Latency&) -> uint64_t { throw std::runtime_error("expected call error"); };
        });
    } catch (const std::runtime_error&) { caught = true; }
    Require(caught, "call failure was lost");
    Emit({{"status", "PASS"}, {"simultaneous_callers", entered}});
}
