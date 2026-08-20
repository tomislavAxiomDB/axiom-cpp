#include "compaction_route_pipeline.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <stdexcept>

int main() {
    constexpr size_t kWorkers = 4;
    axiom::CompactionRoutePipeline pipeline(kWorkers);

    // Every worker must be independently runnable. The tasks form a barrier:
    // a pipeline with fewer than four active workers cannot release it.
    auto parallel_batch = pipeline.CreateBatch();
    std::mutex barrier_mutex;
    std::condition_variable barrier_cv;
    size_t arrived = 0;
    bool release = false;
    for (size_t worker = 0; worker < kWorkers; ++worker) {
        pipeline.Submit(parallel_batch, [&] {
            std::unique_lock<std::mutex> lock(barrier_mutex);
            if (++arrived == kWorkers) {
                release = true;
                barrier_cv.notify_all();
            } else {
                barrier_cv.wait(lock, [&] { return release; });
            }
        });
    }
    pipeline.Wait(parallel_batch);

    // A failing item is reported only after every sibling has drained, and a
    // failed batch does not poison the database-owned pool.
    auto failed_batch = pipeline.CreateBatch();
    std::atomic<uint64_t> siblings{0};
    for (size_t worker = 0; worker < kWorkers; ++worker) {
        pipeline.Submit(failed_batch, [&, worker] {
            siblings.fetch_add(1, std::memory_order_relaxed);
            if (worker == 2) throw std::runtime_error("injected route failure");
        });
    }
    bool saw_error = false;
    try {
        pipeline.Wait(failed_batch);
    } catch (const std::runtime_error&) {
        saw_error = true;
    }
    if (!saw_error || siblings.load(std::memory_order_relaxed) != kWorkers) {
        std::cerr << "route batch did not drain before propagating failure\n";
        return 1;
    }

    auto stats = pipeline.GetStats();
    constexpr uint64_t kSubmitted = kWorkers + kWorkers;
    if (stats.workers != kWorkers || stats.submitted != kSubmitted ||
        stats.completed != kSubmitted || stats.active != 0 ||
        stats.peak_active != kWorkers) {
        std::cerr << "unexpected route pipeline stats: workers=" << stats.workers
                  << " submitted=" << stats.submitted
                  << " completed=" << stats.completed
                  << " active=" << stats.active
                  << " peak_active=" << stats.peak_active
                  << " peak_queued=" << stats.peak_queued << '\n';
        return 1;
    }

    std::cout << "compaction route pipeline test passed\n";
    return 0;
}
