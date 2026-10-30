#pragma once
#include "read_workload_common.h"
#include "load_work_queue.h"

namespace {
struct ConcurrentReadResult {
    Latency latency;
    uint64_t keys = 0, finished_ns = 0;
    double seconds = 0;
    std::vector<uint64_t> caller_calls;
    std::vector<double> caller_seconds;
};
struct NoLoadFinish { void operator()(size_t) const {} };
uint64_t LoadClaimLimit(const Json& configuration, uint64_t callers, uint64_t entry_bytes) {
    Require(callers && entry_bytes, "invalid load scheduling dimensions");
    const uint64_t bytes = configuration.contains("wal_max_bytes")
        ? configuration.at("wal_max_bytes").get<uint64_t>()
        : configuration.at("write_buffer_bytes").get<uint64_t>() / callers;
    Require(bytes != 0, "missing recorded load byte budget");
    return std::max<uint64_t>(1, bytes / entry_bytes);
}

// Each caller owns its buffers, iterator and histogram. Only the coordinator
// emits progress; no global per-operation counter serializes engine calls.
// Read query ordinal = caller + local_call * callers, independent of scheduling.
// Loads instead reserve disjoint chunks; the worker finish hook is timed.
// Factories finish before the common timed start. All callers drain before
// returning, so their borrowed database/snapshot lifetimes remain valid.
template<class Factory, class Finish = NoLoadFinish>
ConcurrentReadResult ConcurrentReadPhase(const std::string& phase, size_t callers,
                                        uint64_t minimum_calls, uint64_t duration_ns,
                                        Factory factory, LoadWorkQueue* load = nullptr,
                                        Finish finish = {}) {
    Require(callers != 0, "phase requires callers");
    struct alignas(64) Progress { std::atomic<uint64_t> calls{0}, keys{0}; };
    auto progress = std::make_unique<Progress[]>(callers);
    std::atomic<bool> start{false}, cancel{false};
    std::atomic<size_t> ready{0};
    uint64_t deadline = 0;
    std::vector<std::future<ConcurrentReadResult>> jobs;
    // Release before future destruction even if thread creation fails.
    struct Release { std::atomic<bool>& start; ~Release() { start.store(true, std::memory_order_release); } } release{start};
    for (size_t caller = 0; caller < callers; ++caller) {
        jobs.push_back(std::async(std::launch::async, [&, caller] {
            bool announced = false;
            try {
                auto operation = factory(caller);
                ready.fetch_add(1); announced = true;
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                ConcurrentReadResult result;
                const auto execute = [&](uint64_t ordinal) {
                    result.keys += operation(ordinal, result.latency);
                    if ((result.latency.count & 63) == 0) {
                        progress[caller].calls.store(result.latency.count, std::memory_order_relaxed);
                        progress[caller].keys.store(result.keys, std::memory_order_relaxed);
                    }
                };
                if (load) {
                    uint64_t first, end;
                    while (!cancel.load(std::memory_order_relaxed) && load->Claim(first, end))
                        for (auto ordinal = first; ordinal < end && !cancel.load(std::memory_order_relaxed); ++ordinal)
                            execute(ordinal);
                } else {
                    for (uint64_t ordinal = caller;
                         !cancel.load(std::memory_order_relaxed) &&
                             (ordinal < minimum_calls || Ns() < deadline);
                         ordinal += callers) execute(ordinal);
                }
                if (!cancel.load(std::memory_order_relaxed)) finish(caller);
                result.finished_ns = Ns();
                progress[caller].calls.store(result.latency.count, std::memory_order_relaxed);
                progress[caller].keys.store(result.keys, std::memory_order_relaxed);
                return result;
            } catch (...) {
                cancel.store(true);
                if (!announced) ready.fetch_add(1);
                throw;
            }
        }));
    }
    while (ready.load() != callers) std::this_thread::yield();
    const auto begin = Ns(); deadline = begin + duration_ns;
    start.store(true, std::memory_order_release);
    ConcurrentReadResult total;
    std::exception_ptr error;
    for (auto& job : jobs) {
        while (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            uint64_t calls = 0, keys = 0;
            for (size_t i = 0; i < callers; ++i) {
                calls += progress[i].calls.load(std::memory_order_relaxed);
                keys += progress[i].keys.load(std::memory_order_relaxed);
            }
            Emit({{"event", "progress"}, {"phase", phase}, {"completed", calls},
                  {"keys", keys}, {"read_callers", callers}, {"seconds", (Ns() - begin) / 1e9}});
        }
        try {
            auto result = job.get();
            total.latency.Merge(result.latency); total.keys += result.keys;
            total.finished_ns = std::max(total.finished_ns, result.finished_ns);
            total.caller_calls.push_back(result.latency.count);
            total.caller_seconds.push_back((result.finished_ns - begin) / 1e9);
        } catch (...) { if (!error) error = std::current_exception(); }
    }
    if (error) std::rethrow_exception(error);
    total.seconds = (total.finished_ns - begin) / 1e9;
    return total;
}

template<class Factory, class Finish = NoLoadFinish>
ConcurrentReadResult ConcurrentLoadPhase(const std::string& phase, size_t callers,
                                        uint64_t records, Factory factory, Finish finish = {},
                                        uint64_t claim_limit = UINT64_MAX) {
    LoadWorkQueue queue(records, callers, claim_limit);
    Emit({{"event", "load-scheduling"}, {"policy", "shared-chunks-v2"},
          {"records", records}, {"callers", callers}, {"chunk_ordinals", queue.chunk()}});
    return ConcurrentReadPhase(phase, callers, records, 0, std::move(factory), &queue, std::move(finish));
}
} // namespace
