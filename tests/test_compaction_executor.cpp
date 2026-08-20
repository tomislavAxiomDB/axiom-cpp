#include "compaction_executor.h"
#include "compaction_read_pipeline.h"
#include "io_account.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

int main() {
    axiom::CompactionExecutor executor(4);
    const auto read_stats = executor.read_pipeline()->GetStats();
    const auto io_stats = axiom::IoScheduler::Instance().GetStats();
    if (read_stats.capacity != io_stats.slots) {
        std::cerr << "read pipeline capacity did not follow scheduler: read="
                  << read_stats.capacity << " scheduler=" << io_stats.slots
                  << '\n';
        return 1;
    }

    std::vector<std::atomic<unsigned>> visits(17);
    for (auto& visit : visits) visit.store(0, std::memory_order_relaxed);
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    size_t arrived = 0;
    bool release = false;

    executor.Run(visits.size(), [&](size_t ordinal) {
        {
            std::unique_lock<std::mutex> lock(gate_mutex);
            ++arrived;
            if (arrived == 4) {
                release = true;
                gate_cv.notify_all();
            } else {
                gate_cv.wait(lock, [&release] { return release; });
            }
        }
        visits[ordinal].fetch_add(1, std::memory_order_relaxed);
    });

    for (size_t i = 0; i < visits.size(); ++i) {
        if (visits[i].load(std::memory_order_relaxed) != 1) {
            std::cerr << "task " << i << " was not executed exactly once\n";
            return 1;
        }
    }
    auto stats = executor.GetStats();
    if (stats.active_workers != 0 || stats.peak_workers != 4 ||
        stats.batches != 1 || stats.tasks != visits.size()) {
        std::cerr << "unexpected executor stats: active=" << stats.active_workers
                  << " peak=" << stats.peak_workers
                  << " batches=" << stats.batches
                  << " tasks=" << stats.tasks << '\n';
        return 1;
    }

    std::atomic<unsigned> completed{0};
    bool saw_exception = false;
    try {
        executor.Run(8, [&](size_t ordinal) {
            completed.fetch_add(1, std::memory_order_relaxed);
            if (ordinal == 3) throw std::runtime_error("injected task failure");
        });
    } catch (const std::runtime_error&) {
        saw_exception = true;
    }
    if (!saw_exception || completed.load(std::memory_order_relaxed) != 8) {
        std::cerr << "batch did not drain every sibling before propagating failure\n";
        return 1;
    }

    // The pool remains reusable after a failed batch.
    std::atomic<unsigned> reused{0};
    executor.Run(5, [&](size_t) {
        reused.fetch_add(1, std::memory_order_relaxed);
    });
    if (reused.load(std::memory_order_relaxed) != 5) {
        std::cerr << "executor was not reusable after failure\n";
        return 1;
    }

    std::cout << "compaction executor test passed\n";
    return 0;
}
