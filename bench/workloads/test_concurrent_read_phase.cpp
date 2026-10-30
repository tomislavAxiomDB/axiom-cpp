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
    // One held worker must own only its current chunk. The other worker can
    // drain all remaining ranges instead of waiting behind a fixed partition.
    LoadWorkQueue queue(101, 2);
    uint64_t first, end;
    Require(queue.Claim(first, end) && first == 0, "first chunk missing");
    const auto held_end = end;
    auto helper = std::async(std::launch::async, [&] {
        uint64_t begin, limit, next = held_end;
        while (queue.Claim(begin, limit)) {
            Require(begin == next && limit > begin, "load chunks overlap or skip");
            next = limit;
        }
        return next;
    });
    Require(helper.wait_for(std::chrono::seconds(5)) == std::future_status::ready && helper.get() == 101,
            "held loader prevented independent claims");
    Require(held_end <= queue.chunk(), "held loader reserved more than one chunk");
    for (auto& count : visits) count.store(0);
    std::array<std::atomic<unsigned>, callers> finished{};
    result = ConcurrentLoadPhase("dynamic-load-fixture", callers, visits.size(), [&](size_t) {
        return [&](uint64_t ordinal, Latency& latency) {
            Require(ordinal < visits.size() && visits[ordinal].fetch_add(1) == 0, "duplicate load ordinal");
            latency.Add(1); return uint64_t{1};
        };
    }, [&](size_t caller) { ++finished[caller]; });
    Require(result.keys == visits.size() && result.latency.count == visits.size(), "dynamic load count mismatch");
    for (const auto& count : visits) Require(count.load() == 1, "load ordinal skipped");
    for (const auto& count : finished) Require(count.load() == 1, "worker final commit hook skipped or repeated");
    Require(result.caller_seconds.size() == callers, "loader completion times missing");
    LoadWorkQueue bounded(19, 2);
    uint64_t count = 0;
    while (bounded.Claim(first, end, 3)) { Require(end-first <= 3, "native batch limit exceeded"); count += end-first; }
    Require(count == 19, "bounded claims lost rows");
    LoadWorkQueue budgeted(999561142, 16, 256);
    Require(budgeted.chunk() == 256 && budgeted.Claim(first,end) && end-first == 256,
            "representative load ignored its native batch limit");
    LoadWorkQueue huge(UINT64_MAX, 2);
    count = 0;
    while (huge.Claim(first, end)) { Require(first == count && end > first, "claim overflow"); count = end; }
    Require(count == UINT64_MAX, "large load truncated");
    caught = false;
    try {
        ConcurrentLoadPhase("finish-error", 2, 7, [](size_t) {
            return [](uint64_t, Latency& latency) { latency.Add(1); return uint64_t{1}; };
        }, [](size_t) { throw std::runtime_error("expected final commit failure"); });
    } catch (const std::runtime_error&) { caught = true; }
    Require(caught, "final commit failure was lost");
    Emit({{"status", "PASS"}, {"simultaneous_callers", entered}});
}
