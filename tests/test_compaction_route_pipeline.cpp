#include "compaction_route_pipeline.h"
#include "compaction.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <stdexcept>

int main() {
    // Stable-bottom relocation is generated only for an actual state change:
    // a newcomer needs a destination route, a non-resident routed contributor
    // needs retirement, and a width epoch needs regeneration.  A resident-only
    // key (including a newer memory-only contributor) is already represented
    // by the retained stable witness and must be omitted before serialization.
    const std::vector<uint8_t> routed{1, 1, 0};
    if (axiom::BottomRouteMutationRequired(false, 0, {0}, routed) ||
        axiom::BottomRouteMutationRequired(false, 0, {0, 2}, routed) ||
        !axiom::BottomRouteMutationRequired(false, 0, {1}, routed) ||
        !axiom::BottomRouteMutationRequired(false, 0, {0, 1}, routed) ||
        !axiom::BottomRouteMutationRequired(true, 0, {0}, routed) ||
        !axiom::BottomRouteMutationRequired(false, -1, {1}, routed)) {
        std::cerr << "stable-bottom route mutation predicate mismatch\n";
        return 1;
    }

    // Small upper epochs retain the per-job shape. At exactly 32 MiB of real
    // one-bit population, upper epochs borrow all range workers in two waves
    // and become eligible for adaptive domains. Bottom epochs always use that
    // aggregate shape; none of these choices changes the memory allowance.
    constexpr uint64_t kLargeUpperBudget = 32ULL << 20;
    const auto small_upper = axiom::PlanExternalRouteEpoch(
        false, kLargeUpperBudget - 1, 2, 8);
    const auto large_upper = axiom::PlanExternalRouteEpoch(
        false, kLargeUpperBudget, 2, 8);
    const auto bottom = axiom::PlanExternalRouteEpoch(
        true, 1, 2, 8);
    if (small_upper.desired_partitions != 4 ||
        small_upper.baseline_domain_bits != 6 ||
        small_upper.maximum_domain_bits != 6 ||
        large_upper.desired_partitions != 16 ||
        large_upper.baseline_domain_bits != 6 ||
        large_upper.maximum_domain_bits != 9 ||
        bottom.desired_partitions != 16 ||
        bottom.baseline_domain_bits != 8 ||
        bottom.maximum_domain_bits != 9) {
        std::cerr << "external route epoch plan mismatch\n";
        return 1;
    }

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

    // Domain consolidation submits an accumulated successor from inside the
    // current task, before that task decrements the batch count. Wait must
    // include the dynamically chained item instead of observing a transient
    // zero between generations.
    auto chained_batch = pipeline.CreateBatch();
    std::atomic<uint64_t> chain_steps{0};
    pipeline.Submit(chained_batch, [&] {
        chain_steps.fetch_add(1, std::memory_order_relaxed);
        pipeline.Submit(chained_batch, [&] {
            chain_steps.fetch_add(1, std::memory_order_relaxed);
        });
    });
    pipeline.Wait(chained_batch);
    if (chain_steps.load(std::memory_order_relaxed) != 2) {
        std::cerr << "route batch did not wait for chained successor\n";
        return 1;
    }

    auto stats = pipeline.GetStats();
    constexpr uint64_t kSubmitted = kWorkers + kWorkers + 2;
    if (stats.workers != kWorkers || stats.submitted != kSubmitted ||
        stats.completed != kSubmitted || stats.active != 0 ||
        stats.peak_active != kWorkers || stats.worker_wall_ns == 0 ||
        stats.worker_cpu_ns == 0 ||
        stats.worker_cpu_ns > stats.worker_wall_ns) {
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
