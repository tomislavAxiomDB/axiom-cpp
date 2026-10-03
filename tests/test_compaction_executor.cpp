#include "compaction_executor.h"
#include "merge_pace.h"
#include "compaction_read_pipeline.h"
#include "compaction_route_pipeline.h"

#include <algorithm>
#include <array>
#include <memory>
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

bool CheckIdleRouteHelping() {
    // All dedicated workers stay occupied by one parent and ordinary blockers.
    // Only one newly idle range worker can execute the parent's queued children.
    axiom::CompactionExecutor executor(2);
    auto& route = *executor.route_pipeline();
    const size_t dedicated = route.worker_count();
    const size_t hardware = std::max<size_t>(
        1, std::thread::hardware_concurrency());
    if (dedicated != (hardware > 2 ? hardware - 2 : 1)) return false;
    const auto blockers = route.CreateBatch();
    const auto chain = route.CreateBatch();
    std::mutex mutex;
    std::condition_variable changed;
    size_t ranges_entered = 0, routes_entered = 0;
    bool release_one = false, release_all = false, release_successor = false;
    bool successor_entered = false;
    std::array<bool, 3> child_entered{}, release_child{};
    std::thread::id expected_helper;
    std::atomic<bool> failed{false}, short_ran{false}, waiter_returned{false};
    std::atomic<bool> waiter_caught{false}, range_returned{false};
    std::atomic<unsigned> children{0}, nested_children{0}, successors{0};

    auto wait_for = [&](const auto& predicate) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(5), predicate);
    };
    std::thread ranges([&] {
        try {
            executor.Run(2, [&](size_t ordinal) {
                std::unique_lock<std::mutex> lock(mutex);
                if (ordinal == 0) expected_helper = std::this_thread::get_id();
                ++ranges_entered;
                changed.notify_all();
                changed.wait(lock, [&] {
                    return release_all || (ordinal == 0 && release_one);
                });
            });
        } catch (...) { failed.store(true); }
        range_returned.store(true);
    });
    bool established = wait_for([&] { return ranges_entered == 2; });
    for (size_t i = 1; i < dedicated; ++i) {
        route.Submit(blockers, [&] {
            std::unique_lock<std::mutex> lock(mutex);
            ++routes_entered;
            changed.notify_all();
            changed.wait(lock, [&] { return release_all; });
        });
    }
    established = wait_for([&] { return routes_entered + 1 == dedicated; }) &&
                  established;
    route.AccountRouteMemory(100, 20, 3);
    route.Submit(chain, [&] {
        std::exception_ptr child_error;
        try {
            route.RunCooperatively(3, [&](size_t ordinal) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    const bool borrowed = std::this_thread::get_id() == expected_helper;
                    if (borrowed != (ordinal != 0)) failed.store(true);
                }
                if (ordinal == 1) {
                    bool caught = false;
                    try {
                        route.RunCooperatively(3, [&](size_t nested) {
                            nested_children.fetch_add(1);
                            if (nested == 1)
                                throw std::runtime_error("nested helper failure");
                        });
                    } catch (const std::runtime_error&) { caught = true; }
                    if (!caught || nested_children.load() != 3) failed.store(true);
                }
                if (ordinal == 2 && !short_ran.load()) failed.store(true);
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    child_entered[ordinal] = true;
                    changed.notify_all();
                    changed.wait(lock, [&] {
                        return release_child[ordinal] || release_all;
                    });
                }
                children.fetch_add(1);
                if (ordinal == 1)
                    throw std::runtime_error("helper child failure");
            });
        } catch (...) { child_error = std::current_exception(); }
        if (!child_error || children.load() != 3) failed.store(true);
        // Public successors remain on dedicated workers. Their outstanding
        // count is established before the parent propagates its child error.
        route.Submit(chain, [&] {
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (std::this_thread::get_id() == expected_helper) failed.store(true);
                successor_entered = true;
                changed.notify_all();
                changed.wait(lock, [&] {
                    return release_successor || release_all;
                });
            }
            successors.fetch_add(1);
            route.ReleaseRouteMemory(100, 20, 3);
        });
        if (child_error) std::rethrow_exception(child_error);
    });
    std::thread waiter([&] {
        try { route.Wait(chain); }
        catch (const std::runtime_error&) { waiter_caught.store(true); }
        catch (...) { failed.store(true); }
        waiter_returned.store(true);
        changed.notify_all();
    });
    // The dedicated parent self-helps child zero before either range can help.
    established = wait_for([&] { return child_entered[0]; }) && established;
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_one = true;
    }
    changed.notify_all();
    established = wait_for([&] { return child_entered[1]; }) && established;
    const auto during_route = route.GetStats();
    const auto during_range = executor.GetStats();
    const bool one_physical_helper = established &&
        during_route.workers == dedicated &&
        during_route.active == dedicated + 1 &&
        during_route.helper_active == 1 &&
        during_range.active_workers == 1 && !range_returned.load();

    std::thread short_job([&] {
        try { executor.Run(1, [&](size_t) { short_ran.store(true); }); }
        catch (...) { failed.store(true); }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (established && executor.GetStats().queued_tasks != 1 &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool short_queued = established && executor.GetStats().queued_tasks == 1;
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_child[1] = true;
    }
    changed.notify_all();
    const bool next_child_started = wait_for([&] { return child_entered[2]; });
    const bool range_preempted_parent = next_child_started && short_ran.load() &&
        !waiter_returned.load() && children.load() == 1;
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_child[0] = release_child[2] = true;
    }
    changed.notify_all();
    const bool successor_started = wait_for([&] { return successor_entered; });
    const bool lifetime_held = successor_started && !waiter_returned.load() &&
        route.GetRouteMemoryStats().gate_reserved_live_bytes == 123;
    {
        // Failure cleanup too: a staged timeout cannot leave any gate closed.
        std::lock_guard<std::mutex> lock(mutex);
        release_successor = release_all = true;
    }
    changed.notify_all();
    short_job.join();
    ranges.join();
    waiter.join();
    route.Wait(blockers);
    const auto route_stats = route.GetStats();
    const auto range_stats = executor.GetStats();
    if (!one_physical_helper || !short_queued || !range_preempted_parent ||
        !lifetime_held || failed.load() || !waiter_caught.load() ||
        children.load() != 3 || nested_children.load() != 3 || successors.load() != 1 ||
        route_stats.submitted != dedicated + 4 ||
        route_stats.completed != route_stats.submitted ||
        route_stats.helper_tasks != 2 || route_stats.helper_peak_active != 1 ||
        route_stats.helper_active != 0 || route_stats.active != 0 ||
        route_stats.peak_active != dedicated + 1 ||
        range_stats.tasks != 3 || range_stats.active_workers != 0 ||
        range_stats.queued_tasks != 0 || range_stats.peak_workers != 2 ||
        route.GetRouteMemoryStats().gate_reserved_live_bytes != 0) {
        std::cerr << "idle child helper violated priority, join, error, or accounting\n";
        return false;
    }
    return true;
}

bool CheckRouteHelperTeardown() {
    auto executor = std::make_unique<axiom::CompactionExecutor>(2);
    auto* route = executor->route_pipeline();
    const size_t dedicated = route->worker_count();
    const auto batch = route->CreateBatch();
    std::mutex mutex;
    std::condition_variable changed;
    std::array<std::thread::id, 2> range_ids;
    size_t identified = 0, blockers_entered = 0, children_entered = 0;
    size_t helpers_submitted = 0;
    bool release_helpers = false, release_dedicated = false;
    std::atomic<bool> failed{false}, destroy_started{false}, destroy_finished{false};
    std::atomic<unsigned> parents_done{0}, children_done{0}, successors_done{0};
    executor->Run(2, [&](size_t ordinal) {
        std::unique_lock<std::mutex> lock(mutex);
        range_ids[ordinal] = std::this_thread::get_id();
        ++identified;
        changed.notify_all();
        if (!changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return identified == 2;
            }))
            throw std::runtime_error("range-thread identification timed out");
    });
    for (size_t i = 1; i < dedicated; ++i) {
        route->Submit(batch, [&] {
            std::unique_lock<std::mutex> lock(mutex);
            ++blockers_entered;
            changed.notify_all();
            changed.wait(lock, [&] { return release_dedicated; });
            parents_done.fetch_add(1);
        });
    }
    bool established = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        established = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return blockers_entered + 1 == dedicated;
        });
    }
    route->Submit(batch, [&] {
        route->RunCooperatively(3, [&](size_t) {
            const auto id = std::this_thread::get_id();
            const bool helper = id == range_ids[0] || id == range_ids[1];
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++children_entered;
                changed.notify_all();
                changed.wait(lock, [&] {
                    return helper ? release_helpers : release_dedicated;
                });
            }
            // Executor joins helpers before route member destruction. These
            // ordinary successors therefore remain valid through that join.
            if (helper) {
                try {
                    route->Submit(batch, [&] { successors_done.fetch_add(1); });
                } catch (...) { failed.store(true); }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++helpers_submitted;
                }
                changed.notify_all();
            }
            children_done.fetch_add(1);
        });
        parents_done.fetch_add(1);
    });
    bool saturated = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        saturated = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return children_entered == 3;
        }) && established;
    }
    if (!saturated) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            release_helpers = release_dedicated = true;
        }
        changed.notify_all();
        route->Wait(batch);
        std::cerr << "idle workers failed to join the independent child wave\n";
        return false;
    }
    const auto stats = route->GetStats();
    const bool physical_bound = stats.workers == dedicated &&
        stats.active == dedicated + 2 && stats.helper_active == 2 &&
        executor->GetStats().active_workers == 0;
    std::thread destroyer([&, owned = std::move(executor)]() mutable {
        destroy_started.store(true);
        changed.notify_all();
        owned.reset();
        destroy_finished.store(true);
        changed.notify_all();
    });
    bool held = false, submitted = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        held = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return destroy_started.load();
        }) && !destroy_finished.load();
        release_helpers = true;
        changed.notify_all();
        submitted = changed.wait_for(lock, std::chrono::seconds(5), [&] {
            return helpers_submitted == 2;
        }) && !destroy_finished.load();
        release_dedicated = true;
    }
    changed.notify_all();
    destroyer.join();
    // No pipeline/executor access after ownership moved to the destroyer.
    if (!physical_bound || !held || !submitted || failed.load() ||
        !destroy_finished.load() || parents_done.load() != dedicated ||
        children_done.load() != 3 || successors_done.load() != 2) {
        std::cerr << "route child helper or wakeup outlived its executor\n";
        return false;
    }
    return true;
}

// The pace law: deadline + idle share of the foreground's read bandwidth.
bool CheckMergePaceLaw() {
    using axiom::MergePaceInputs;
    auto rate = [](double s, double fg, double ingest, uint64_t remaining, uint64_t slack) {
        MergePaceInputs in; in.idle_share = s; in.foreground_read_bps = fg; in.ingest_bps = ingest;
        in.remaining_work_bytes = remaining; in.slack_bytes = slack;
        return axiom::MergeByteRate(in);
    };
    // Idle foreground, a merge already due, or no foreground device reads: unlimited.
    if (rate(1.0, 1e9, 1e6, 1u << 30, 1u << 20) || rate(0.5, 1e9, 1e6, 1u << 30, 0) ||
        rate(0.5, 0, 1e6, 1u << 30, 1u << 20)) {
        std::cerr << "pace law limited an idle, due or read-free merge\n";
        return false;
    }
    // Saturated foreground keeps exactly the deadline rate: remaining work by
    // the time `slack` more bytes are ingested at `ingest` bytes/s.
    const auto saturated = rate(0.0, 2e9, 8e6, 4000000000ull, 1000000000ull);
    if (!saturated || *saturated != 4.0 * 8e6) {
        std::cerr << "saturated pace is not the deadline rate\n";
        return false;
    }
    // The spare term is s/(1-s) of the foreground read rate and grows with idleness.
    const auto half = rate(0.5, 1e9, 0, 1, 1), light = rate(0.8, 1e9, 0, 1, 1);
    if (!half || !light || *half != 1e9 || !(*light > 3.9e9 && *light < 4.1e9)) {
        std::cerr << "spare pace is not the idle callers' share of foreground reads\n";
        return false;
    }
    // Relief beyond the headroom (spare) makes the merge unlimited: its
    // completion repays every displaced byte sooner. Relief within the
    // headroom leaves the smooth deadline + spare rate unchanged.
    {
        MergePaceInputs in; in.idle_share = 0.0; in.foreground_read_bps = 2e9; in.ingest_bps = 8e6;
        in.remaining_work_bytes = 4000000000ull; in.slack_bytes = 1000000000ull; in.relief_bps = 5e8;
        if (axiom::MergeByteRate(in)) {
            std::cerr << "saturated merge with relief beyond the headroom was paced\n";
            return false;
        }
        in.idle_share = 0.5; in.relief_bps = 5e8;   // spare = 2e9 > relief
        const auto within = axiom::MergeByteRate(in);
        in.relief_bps = -1;
        const auto none = axiom::MergeByteRate(in);
        if (!within || *within != 4.0 * 8e6 + 2e9 || !none || *none != *within) {
            std::cerr << "relief within the headroom changed the smooth rate\n";
            return false;
        }
    }
    // The range share is the merge's fraction of device reads at its rate.
    if (axiom::MergeRateShare(std::nullopt, 1e9) != 1.0 || axiom::MergeRateShare(1e9, 0) != 1.0 ||
        axiom::MergeRateShare(1e9, 1e9) != 0.5 || axiom::MergeRateShare(0.0, 1e9) != 0.0 ||
        axiom::MergeRateShare(3e9, 1e9) != 0.75) {
        std::cerr << "rate share is not rate / (rate + foreground reads)\n";
        return false;
    }
    if (axiom::MergeRangeAllowance(0.0, 16) != 1 || axiom::MergeRangeAllowance(1.0, 16) != 16 ||
        axiom::MergeRangeAllowance(0.5, 9) != 5 || axiom::MergeRangeAllowance(0.9, 1) != 1) {
        std::cerr << "range allowance is not one-to-width linear in the rate share\n";
        return false;
    }
    return true;
}

// Range-dispatch pacing: a gate that admits only when nothing is running
// keeps the batch strictly serial; an always-open gate runs ranges
// concurrently; every ordinal runs exactly once and a failure still drains
// the submitted siblings.
bool CheckGatedDispatch() {
    axiom::CompactionExecutor executor(4);
    {
        constexpr size_t tasks = 12;
        std::vector<std::atomic<unsigned>> visits(tasks);
        for (auto& v : visits) v.store(0);
        std::atomic<unsigned> live{0}, peak{0};
        size_t gate_calls = 0, last_submitted = 0;
        bool monotone = true;
        const axiom::CompactionExecutor::DispatchGate serial =
            [&](size_t submitted, size_t running, size_t total) {
                ++gate_calls;
                if (submitted < last_submitted || submitted == 0 || submitted >= total) monotone = false;
                last_submitted = submitted;
                return running == 0;
            };
        last_submitted = 0;
        executor.RunGated(tasks, [&](size_t ordinal) {
            const unsigned now = live.fetch_add(1) + 1;
            unsigned seen = peak.load();
            while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            visits[ordinal].fetch_add(1);
            live.fetch_sub(1);
        }, axiom::CompactionExecutor::WorkClass::kRequired, serial);
        for (size_t i = 0; i < tasks; ++i)
            if (visits[i].load() != 1) {
                std::cerr << "gated task " << i << " not executed exactly once\n";
                return false;
            }
        if (peak.load() != 1 || !monotone || gate_calls < tasks - 1) {
            std::cerr << "serial gate did not serialize ranges: peak=" << peak.load()
                      << " monotone=" << monotone << " calls=" << gate_calls << '\n';
            return false;
        }
    }
    {
        constexpr size_t tasks = 8;
        std::mutex m;
        std::condition_variable cv;
        size_t arrived = 0;
        bool release = false;
        const axiom::CompactionExecutor::DispatchGate open =
            [](size_t, size_t, size_t) { return true; };
        executor.RunGated(tasks, [&](size_t) {
            std::unique_lock<std::mutex> lock(m);
            if (++arrived == 4) { release = true; cv.notify_all(); }
            // Four workers must be concurrently inside the batch.
            if (!cv.wait_for(lock, std::chrono::seconds(10), [&] { return release; }))
                throw std::runtime_error("open gate did not run ranges concurrently");
        }, axiom::CompactionExecutor::WorkClass::kRequired, open);
    }
    {
        std::atomic<unsigned> completed{0};
        bool saw_exception = false;
        const axiom::CompactionExecutor::DispatchGate serial =
            [](size_t, size_t running, size_t) { return running == 0; };
        try {
            executor.RunGated(6, [&](size_t ordinal) {
                completed.fetch_add(1);
                if (ordinal == 2) throw std::runtime_error("injected gated failure");
            }, axiom::CompactionExecutor::WorkClass::kRequired, serial);
        } catch (const std::runtime_error&) {
            saw_exception = true;
        }
        if (!saw_exception || completed.load() != 6) {
            std::cerr << "gated batch did not run every ordinal before failing: completed="
                      << completed.load() << '\n';
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    if (!CheckMergePaceLaw() || !CheckGatedDispatch()) return 1;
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

    if (!CheckOverdecomposedFairness() || !CheckOverdecomposedExceptionLifetime() ||
        !CheckIdleRouteHelping() || !CheckRouteHelperTeardown())
        return 1;

    std::cout << "compaction executor test passed\n";
    return 0;
}
