#include "compaction_route_pipeline.h"
#include "compaction.h"
#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <limits>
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

    // Every external epoch uses the executor which owns it. Its shape cannot
    // jump at a database-population threshold.
    const auto epoch_plan = axiom::PlanExternalRouteEpoch(2, 8);
    if (epoch_plan.desired_partitions != 8) {
        std::cerr << "external route epoch plan mismatch\n";
        return 1;
    }

    // Route radix width is derived from the exact fold population, memory
    // gate, worker count, and chunk geometry. This representative geometry
    // requires more than the former nine-bit ceiling; the result must still
    // fit the producer gate and use one aligned block per domain.
    constexpr uint64_t kRouteGate = 278ULL << 20;
    const auto domains = axiom::PlanExternalRouteDomains(
        UINT64_C(2333091668), kRouteGate, 1, false, 8,
        UINT64_C(1) << 22, 22, 9, 24, 5);
    const uint64_t producer_bytes =
        static_cast<uint64_t>(domains.domain_count) *
        domains.direct_block_bytes +
        domains.producer_staging_reserved_bytes +
        domains.extent_index_bytes + domains.scheduler_metadata_bytes;
    if (domains.domain_count != (size_t{1} << domains.domain_bits) ||
        domains.domain_count <= 512 || domains.projected_lanes != 24 ||
        domains.retirement_domain_bits != 9 ||
        domains.retirement_domain_count != 512 ||
        domains.domain_count % domains.retirement_domain_count != 0 ||
        domains.producer_block_records == 0 ||
        domains.direct_block_bytes == 0 ||
        domains.direct_block_bytes % 4096 != 0 ||
        domains.extent_capacity == 0 || producer_bytes > kRouteGate) {
        std::cerr << "adaptive external route-domain plan mismatch: bits="
                  << domains.domain_bits
                  << " domains=" << domains.domain_count
                  << " lanes=" << domains.projected_lanes
                  << " producer=" << producer_bytes << '\n';
        return 1;
    }

    // The measured 2B deep-fold geometry used to consume 150,011,904 of its
    // 153,491,440-byte allowance: 120 MiB of writer blocks alone. Preserve
    // all 24 mutation lanes while bounding the writer matrix to four 1 MiB
    // requests per live worker (96 MiB here), independent of route-domain
    // count.
    const auto measured_fold = axiom::PlanExternalRouteDomains(
        UINT64_C(1227931520), UINT64_C(153491440), 1, false, 7,
        UINT64_C(2097152), 21, 11, 24, 8);
    const uint64_t measured_producer_bytes =
        static_cast<uint64_t>(measured_fold.domain_count) *
            measured_fold.direct_block_bytes +
        measured_fold.producer_staging_reserved_bytes +
        measured_fold.extent_index_bytes +
        measured_fold.scheduler_metadata_bytes;
    if (measured_fold.domain_count != 2048 ||
        measured_fold.projected_lanes != 24 ||
        measured_fold.direct_block_bytes != 49152 ||
        measured_fold.extent_index_bytes > (4ULL << 20) ||
        measured_producer_bytes > (119ULL << 20)) {
        std::cerr << "bounded-I/O measured fold plan mismatch: domains="
                  << measured_fold.domain_count
                  << " lanes=" << measured_fold.projected_lanes
                  << " block=" << measured_fold.direct_block_bytes
                  << " producer=" << measured_producer_bytes
                  << " extents=" << measured_fold.extent_index_bytes
                  << '\n';
        return 1;
    }

    // Regression for the measured 1B upper fold which selected 2,048
    // domains but could fund only one 4 KiB block per domain. That multiplied
    // direct writes sixfold and stretched an otherwise equal fold from 21.8s
    // to 53.8s. A coarser exact domain plan fits the same one-bit gate with
    // requests large enough to avoid page-at-a-time journaling.
    const auto one_billion_fold = axiom::PlanExternalRouteDomains(
        UINT64_C(315394240), UINT64_C(39424280), 1, false, 7,
        UINT64_C(524288), 11, 11, 24, 8);
    const uint64_t one_billion_producer_bytes =
        static_cast<uint64_t>(one_billion_fold.domain_count) *
            one_billion_fold.direct_block_bytes +
        one_billion_fold.producer_staging_reserved_bytes +
        one_billion_fold.extent_index_bytes +
        one_billion_fold.scheduler_metadata_bytes;
    if (one_billion_fold.domain_count >= 2048 ||
        one_billion_fold.direct_block_bytes < (48u << 10) ||
        one_billion_fold.projected_lanes == 0 ||
        one_billion_producer_bytes > UINT64_C(39424280)) {
        std::cerr << "1B direct-I/O floor plan mismatch: domains="
                  << one_billion_fold.domain_count
                  << " lanes=" << one_billion_fold.projected_lanes
                  << " block=" << one_billion_fold.direct_block_bytes
                  << " producer=" << one_billion_producer_bytes << '\n';
        return 1;
    }

    // Published geometry is a correctness ceiling. A narrow map may expose
    // fewer independent domains, but the planner must never invent prefixes
    // beyond it in an attempt to hit a tuned concurrency target.
    const auto narrow = axiom::PlanExternalRouteDomains(
        UINT64_C(1000000), 8ULL << 20, 1, false, 8,
        UINT64_C(1) << 3, 3, 2, 24, 2);
    if (narrow.domain_bits > 3 || narrow.domain_count > 8 ||
        narrow.retirement_domain_bits > 2 ||
        narrow.retirement_domain_count > 4 ||
        narrow.projected_lanes > narrow.domain_count) {
        std::cerr << "route-domain geometry ceiling mismatch\n";
        return 1;
    }

    // Packed destination debt includes entry-count, byte, and allocator-page
    // rounding once per possibly touched chunk, and saturates instead of
    // wrapping. This is the credit held until source-domain retirement.
    const uint64_t handle_entry_bytes = axiom::TrlEntriesHandleSlotBytes();
    if (axiom::RouteDestinationDebtUpperBound(0, 7, 1) != 0 ||
        axiom::RouteDestinationDebtUpperBound(1, 7, 1) !=
            22 + handle_entry_bytes ||
        axiom::RouteDestinationDebtUpperBound(100, 7, 10) !=
            296 + 10 * handle_entry_bytes ||
        axiom::RouteDestinationDebtUpperBound(2, 7, 100) !=
            43 + 2 * handle_entry_bytes ||
        axiom::RouteDestinationDebtUpperBound(
            std::numeric_limits<uint64_t>::max(), 7, 1) !=
            std::numeric_limits<uint64_t>::max()) {
        std::cerr << "route destination debt bound mismatch\n";
        return 1;
    }

    constexpr size_t kWorkers = 4;
    axiom::CompactionRoutePipeline pipeline(kWorkers);

    // The database-wide route-memory ledger separates non-Rinne scratch from
    // allocator-visible map reservations. Concurrent transfers aggregate in
    // one gate, peaks remain monotonic, and releases restore exact live zero.
    pipeline.AccountRouteMemory(100, 20, 3);
    pipeline.AccountRouteMemory(40, 5, 2);
    auto route_memory = pipeline.GetRouteMemoryStats();
    if (route_memory.sequence != 2 ||
        route_memory.scratch_reserved_live_bytes != 140 ||
        route_memory.scratch_reserved_peak_bytes != 140 ||
        route_memory.map_debt_reserved_live_bytes != 25 ||
        route_memory.map_debt_reserved_peak_bytes != 25 ||
        route_memory.map_transient_reserved_live_bytes != 5 ||
        route_memory.map_transient_reserved_peak_bytes != 5 ||
        route_memory.gate_reserved_live_bytes != 170 ||
        route_memory.gate_reserved_peak_bytes != 170) {
        std::cerr << "route memory aggregation mismatch\n";
        return 1;
    }
    pipeline.ReleaseRouteMemory(100, 20, 3);
    pipeline.ReleaseRouteMemory(40, 5, 2);
    route_memory = pipeline.GetRouteMemoryStats();
    if (route_memory.sequence != 4 ||
        route_memory.scratch_reserved_live_bytes != 0 ||
        route_memory.map_debt_reserved_live_bytes != 0 ||
        route_memory.map_transient_reserved_live_bytes != 0 ||
        route_memory.gate_reserved_live_bytes != 0 ||
        route_memory.scratch_reserved_peak_bytes != 140 ||
        route_memory.gate_reserved_peak_bytes != 170) {
        std::cerr << "route memory release/peak mismatch\n";
        return 1;
    }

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

    std::cout << "compaction route pipeline test passed: 1B-domains="
              << one_billion_fold.domain_count
              << " block=" << one_billion_fold.direct_block_bytes
              << " lanes=" << one_billion_fold.projected_lanes << '\n';

    const auto inner = axiom::PlanExternalRouteInnerParallel(
        4ULL << 20, 7ULL << 20, 0, 420000, 1, 5459, 7, 16, 24);
    if (inner.lanes != 16 || inner.map_extra_bytes != 0 ||
        (4ULL << 20) + inner.scratch_extra_bytes > (7ULL << 20)) {
        std::cerr << "coarse domain did not lend bounded scratch to workers\n";
        return 1;
    }
    for (uint64_t map_bytes : {UINT64_C(0), UINT64_C(65536), UINT64_C(2097152),
                               UINT64_MAX}) {
        for (uint64_t available : {UINT64_C(4194304), UINT64_C(5000000),
                                   UINT64_C(7340032), UINT64_C(8388608)}) {
            const auto plan = axiom::PlanExternalRouteInnerParallel(
                4ULL << 20, available, map_bytes, 420000, 1, 5459, 7, 16, 24);
            if ((plan.lanes & (plan.lanes - 1)) != 0 || plan.lanes > 24 ||
                plan.scratch_extra_bytes > available - (4ULL << 20) ||
                plan.map_extra_bytes > available - (4ULL << 20) - plan.scratch_extra_bytes ||
                (map_bytes != UINT64_MAX && plan.map_extra_bytes !=
                    (plan.lanes - 1) * map_bytes) ||
                (available == (8ULL << 20) && plan.lanes != 1)) {
                std::cerr << "inner route plan exceeded its unchanged gate\n";
                return 1;
            }
        }
    }
    if (axiom::PlanExternalRouteInnerParallel(
            4ULL << 20, 7ULL << 20, 0, 420000, 1, 5459, 7, 7, 24).lanes != 1 ||
        axiom::PlanExternalRouteInnerParallel(
            4ULL << 20, 7ULL << 20, 0, 420000, 1, 5459, 7, 8, 24).lanes != 2) {
        std::cerr << "inner route plan split a mutation chunk\n";
        return 1;
    }

    // Streaming shares four admitted buffers rather than allocating one per
    // worker. Inner scratch and simultaneous chunk replacements still fit the
    // very same byte gate, even when another complete outer buffer also fits.
    for (uint64_t available : {UINT64_C(4194304), UINT64_C(5000000),
                               UINT64_C(8388608), UINT64_C(16777216)}) {
        const auto plan = axiom::PlanExternalRouteInnerParallel(
            4ULL << 20, available, 65536, 420000, 1, 5459, 7, 16, 6, false);
        if (plan.lanes > 4 || (plan.lanes & (plan.lanes - 1)) != 0 ||
            plan.scratch_extra_bytes > available - (4ULL << 20) ||
            plan.map_extra_bytes > available - (4ULL << 20) - plan.scratch_extra_bytes ||
            plan.map_extra_bytes != (plan.lanes - 1) * 65536 ||
            (available >= (8ULL << 20) && plan.lanes != 4)) {
            std::cerr << "streaming shared batch violated its byte/worker gate\n";
            return 1;
        }
    }

    // Occupy EVERY worker with a parent before any parent forks. A plain
    // submit-and-wait implementation deadlocks here. Also verify that one
    // failing child cannot release its parent's shared arrays early.
    for (bool fail_child : {false, true}) {
        axiom::CompactionRoutePipeline nested(kWorkers);
        auto parents = nested.CreateBatch();
        std::mutex ready_mutex;
        std::condition_variable ready_cv;
        size_t ready = 0;
        std::atomic<uint64_t> children{0};
        std::atomic<uint64_t> joined{0};
        for (size_t parent = 0; parent < kWorkers; ++parent) {
            nested.Submit(parents, [&, parent] {
                {
                    std::unique_lock<std::mutex> lock(ready_mutex);
                    if (++ready == kWorkers) ready_cv.notify_all();
                    else ready_cv.wait(lock, [&] { return ready == kWorkers; });
                }
                std::atomic<uint64_t> own_children{0};
                bool failed = false;
                try {
                    nested.RunCooperatively(16, [&](size_t child) {
                        own_children.fetch_add(1, std::memory_order_relaxed);
                        children.fetch_add(1, std::memory_order_relaxed);
                        if (fail_child && parent == 0 && child == 3)
                            throw std::runtime_error("injected cooperative child failure");
                    });
                } catch (const std::runtime_error&) {
                    failed = true;
                }
                if (own_children.load() != 16 || failed != (fail_child && parent == 0))
                    throw std::runtime_error("cooperative parent returned before children drained");
                joined.fetch_add(1, std::memory_order_relaxed);
            });
        }
        nested.Wait(parents);
        const auto nested_stats = nested.GetStats();
        if (children.load() != kWorkers * 16 || joined.load() != kWorkers ||
            nested_stats.submitted != nested_stats.completed ||
            nested_stats.active != 0 || nested_stats.peak_active > kWorkers) {
            std::cerr << "cooperative worker accounting/drain failed\n";
            return 1;
        }
    }
    std::cout << "bounded inner parallelism and saturated-pool joins passed\n";
    return 0;
}
