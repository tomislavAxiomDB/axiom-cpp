#include "compaction_executor.h"
#include "compaction_read_pipeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

// All eight physical lanes start in a long job. A later short job must run
// at the first finite range boundary, without waiting for the other seven
// ranges or the long job's queued tail. Gates, not elapsed work, establish
// the order; timeouts only turn a scheduler regression into a test failure.
bool CheckOverdecomposedFairness() {
    constexpr size_t workers = 8;
    constexpr size_t long_tasks = 64;
    constexpr size_t short_tasks = 8;
    axiom::CompactionExecutor executor(workers);
    std::vector<std::atomic<unsigned>> long_visits(long_tasks);
    std::vector<std::atomic<unsigned>> short_visits(short_tasks);
    for (auto& visit : long_visits) visit.store(0);
    for (auto& visit : short_visits) visit.store(0);
    std::atomic<unsigned> live{0}, peak{0}, long_completed{0};
    std::atomic<bool> failed{false};
    std::mutex mutex;
    std::condition_variable changed;
    size_t first_wave_arrived = 0;
    bool release_one = false;
    bool release_all = false;
    bool short_returned = false;

    auto enter = [&] {
        const unsigned active = live.fetch_add(1) + 1;
        unsigned previous = peak.load();
        while (previous < active && !peak.compare_exchange_weak(previous, active)) {}
    };
    std::thread long_job([&] {
        try {
            executor.Run(long_tasks, [&](size_t ordinal) {
                enter();
                long_visits[ordinal].fetch_add(1);
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    if (ordinal < workers) {
                        ++first_wave_arrived;
                        changed.notify_all();
                    }
                    changed.wait(lock, [&] {
                        return release_all || (ordinal == 0 && release_one);
                    });
                }
                live.fetch_sub(1);
                long_completed.fetch_add(1);
            });
        } catch (...) {
            failed.store(true);
        }
    });
    bool established = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        established = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return first_wave_arrived == workers;
        });
    }
    std::thread short_job([&] {
        try {
            executor.Run(short_tasks, [&](size_t ordinal) {
                enter();
                short_visits[ordinal].fetch_add(1);
                live.fetch_sub(1);
            });
        } catch (...) {
            failed.store(true);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            short_returned = true;
        }
        changed.notify_all();
    });
    const auto enqueue_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(5);
    while (established && executor.GetStats().queued_tasks <
               long_tasks - workers + short_tasks &&
           std::chrono::steady_clock::now() < enqueue_deadline) {
        std::this_thread::yield();
    }
    const bool short_enqueued = established &&
        executor.GetStats().queued_tasks == long_tasks - workers + short_tasks;
    bool short_finished_before_release = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        release_one = true;
        changed.notify_all();
        if (short_enqueued) {
            short_finished_before_release = changed.wait_for(
                lock, std::chrono::seconds(5), [&] { return short_returned; });
        }
        // The queued long tail is still gated even if its next ordinal has
        // entered the newly free lane after the short job completed.
        short_finished_before_release = short_finished_before_release &&
            long_completed.load() == 1;
        release_all = true;
    }
    changed.notify_all();
    short_job.join();
    long_job.join();

    const auto stats = executor.GetStats();
    bool exact = true;
    for (const auto& visit : long_visits) exact = exact && visit.load() == 1;
    for (const auto& visit : short_visits) exact = exact && visit.load() == 1;
    if (!short_enqueued || !short_finished_before_release || !exact || failed.load() ||
        long_completed.load() != long_tasks || live.load() != 0 || peak.load() != workers ||
        stats.active_workers != 0 || stats.queued_tasks != 0 ||
        stats.peak_workers != workers || stats.tasks != long_tasks + short_tasks) {
        std::cerr << "overdecomposed job did not yield a bounded lane to the short job\n";
        return false;
    }
    return true;
}

bool CheckOverdecomposedExceptionLifetime() {
    constexpr size_t tasks = 64;
    axiom::CompactionExecutor executor(8);
    std::vector<std::atomic<unsigned>> visits(tasks);
    for (auto& visit : visits) visit.store(0);
    std::atomic<unsigned> completed{0};
    std::atomic<bool> returned{false}, caught{false}, touched_after_return{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool failure_thrown = false;
    bool tail_entered = false;
    bool release_tail = false;
    std::thread job([&] {
        try {
            executor.Run(tasks, [&](size_t ordinal) {
                if (returned.load()) touched_after_return.store(true);
                visits[ordinal].fetch_add(1);
                if (ordinal == 0) {
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        failure_thrown = true;
                    }
                    completed.fetch_add(1);
                    changed.notify_all();
                    throw std::runtime_error("overdecomposed task failure");
                }
                if (ordinal + 1 == tasks) {
                    std::unique_lock<std::mutex> lock(mutex);
                    tail_entered = true;
                    changed.notify_all();
                    changed.wait(lock, [&] { return release_tail; });
                }
                if (returned.load()) touched_after_return.store(true);
                completed.fetch_add(1);
            });
        } catch (const std::runtime_error&) {
            caught.store(true);
        }
        returned.store(true);
        changed.notify_all();
    });
    bool held_until_tail = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        held_until_tail = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return failure_thrown && tail_entered;
        }) && !returned.load();
        release_tail = true;
    }
    changed.notify_all();
    job.join();
    bool exact = true;
    for (const auto& visit : visits) exact = exact && visit.load() == 1;
    const auto stats = executor.GetStats();
    if (!held_until_tail || !caught.load() || !exact || touched_after_return.load() ||
        completed.load() != tasks || stats.active_workers != 0 || stats.queued_tasks != 0) {
        std::cerr << "overdecomposed exception escaped before every sibling drained\n";
        return false;
    }
    return true;
}

}  // namespace

int main() {
    axiom::CompactionExecutor executor(4);
    const auto read_stats = executor.read_pipeline()->GetStats();
    if (read_stats.capacity != 4u * 8u) {
        std::cerr << "read pipeline capacity did not follow structural demand: read="
                  << read_stats.capacity << " expected=" << 4u * 8u << '\n';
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

    if (!CheckOverdecomposedFairness() || !CheckOverdecomposedExceptionLifetime())
        return 1;

    std::cout << "compaction executor test passed\n";
    return 0;
}
