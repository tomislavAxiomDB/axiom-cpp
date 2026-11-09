#include "compaction_route_pipeline.h"
#include "compaction.h"
#include "streaming_route_journal.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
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
    const auto short_plan = axiom::PlanExternalRouteEpoch(2, 8, 1ULL << 30);
    const auto long_plan = axiom::PlanExternalRouteEpoch(2, 8, 16ULL << 30);
    const auto maximum_plan = axiom::PlanExternalRouteEpoch(2, 8, UINT64_MAX);
    if (short_plan.desired_partitions != 8 || short_plan.active_partitions != 8 ||
        long_plan.desired_partitions != 64 || long_plan.active_partitions != 8 ||
        maximum_plan.desired_partitions != 128 || maximum_plan.active_partitions != 8) {
        std::cerr << "queued work decomposition changed the live worker bound\n";
        return 1;
    }
    constexpr uint64_t ordinal_extra = 8192;
    const uint64_t original_controls = axiom::StreamingRouteFixedBytes(8, 8, 16, ordinal_extra);
    const uint64_t queued_controls = axiom::StreamingRouteFixedBytes(128, 8, 16, ordinal_extra);
    if (queued_controls - original_controls != 120u * (4096u + ordinal_extra) ||
        queued_controls >= (8u << 20) ||
        axiom::StreamingRouteFixedBytes(8, 9, 16, ordinal_extra) != UINT64_MAX ||
        axiom::StreamingRouteFixedBytes(128, 8, 16, UINT64_MAX) != UINT64_MAX) {
        std::cerr << "queued ordinals acquired producer buffers or escaped the fixed gate\n";
        return 1;
    }

    // V12's queued controls pushed this measured 31-ordinal / 8 MiB epoch
    // across the old one-third cliff: 8 domains visited 66% more packed
    // chunks despite executing fewer route batches. Sixteen domains and
    // 116,000-record nominal buffers fit the SAME gate. With24-byte handles,
    // one block is trimmed to108,750 records to preserve overlap headroom at
    // the SAME reference buffer AND inner-lane width, not at the candidate's
    // larger buffer projection. The equality assertion below also preserves
    // map-overlap multiplicity, rather than merely a minimum CPU lane count.
    constexpr uint64_t streaming_limit = 8u << 20;
    const auto streaming_reference = axiom::PlanStreamingRouteDomains(
        streaming_limit, 31, 8, 8220, 1, false, 11, 65536, 3, 16, 16, true);
    const auto streaming_coalesced = axiom::PlanStreamingRouteDomains(
        streaming_limit, 31, 8, 8220, 1, false, 11, 65536, 6, 16, 16, true);
    const uint64_t streaming_handle_bytes = axiom::TrlEntriesHandleSlotBytes();
    const size_t expected_streaming_capacity =
        streaming_handle_bytes == 24 ? 108750 : 116000;
    if (streaming_reference.domain_count != 8 ||
        streaming_reference.records_per_buffer != 145000 ||
        streaming_reference.fixed_bytes != 1991524 ||
        streaming_coalesced.domain_count != 16 ||
        streaming_coalesced.records_per_buffer != expected_streaming_capacity ||
        streaming_coalesced.fixed_bytes != 3072868 ||
        streaming_coalesced.projected_buffers < streaming_reference.projected_buffers ||
        streaming_coalesced.projected_buffers < 3 ||
        streaming_coalesced.inner_lanes != streaming_reference.inner_lanes ||
        streaming_coalesced.inner_lanes != 4 ||
        streaming_limit - streaming_coalesced.fixed_bytes -
            streaming_reference.projected_buffers * streaming_coalesced.known_mutation_bytes <
                streaming_reference.map_headroom_bytes) {
        std::cerr << "streaming queued-control domain cliff remains or spent parallel headroom\n";
        return 1;
    }
    if (streaming_handle_bytes == 24 &&
        (streaming_reference.known_mutation_bytes != 2139420 ||
         streaming_reference.projected_buffers != 2 ||
         streaming_reference.map_headroom_bytes != 2118244 ||
         streaming_coalesced.known_mutation_bytes != 1569086 ||
         streaming_coalesced.projected_buffers != 3 ||
         streaming_limit - streaming_coalesced.fixed_bytes -
             2u * streaming_coalesced.known_mutation_bytes != 2177568)) {
        std::cerr << "streaming24-byte-handle/common-width rounding regression\n";
        return 1;
    }
    // Independently reconstruct the exact, page-rounded known batch charge;
    // the remaining headroom is NOT a promise that arbitrary map overlap fits.
    auto check_streaming_projection = [](const axiom::StreamingRouteDomainPlan& plan,
            uint64_t limit, size_t producers, size_t mask, bool stable,
            uint32_t bpe, uint64_t chunks, unsigned mutation_bits, size_t workers) {
        using Journal = axiom::detail::StreamingRouteJournal;
        if (plan.domain_count == 0 || plan.projected_buffers == 0) return false;
        const size_t block = (Journal::kBlockBytes - sizeof(Journal::Header) -
            producers * sizeof(uint64_t)) / (8u + mask);
        if (plan.records_per_buffer % block != 0 ||
            plan.domain_count != (size_t{1} << plan.domain_bits) ||
            chunks % plan.domain_count != 0 || plan.fixed_bytes >= limit)
            return false;
        using Wide = unsigned __int128;
        const Wide raw = (Wide{plan.records_per_buffer} * (8u + mask) + 4095u) &
            ~Wide{4095u};
        const Wide whole = raw + axiom::TRLMap::PublishedRelocationScratchUpperBound(
            plan.records_per_buffer, mask, stable, true) +
            axiom::RouteDestinationDebtUpperBound(plan.records_per_buffer, bpe,
                chunks / plan.domain_count);
        if (whole > limit - plan.fixed_bytes) return false;
        const auto inner = axiom::PlanExternalRouteInnerParallel(
            static_cast<uint64_t>(whole), limit - plan.fixed_bytes, 0,
            plan.records_per_buffer, mask, block, plan.domain_bits, mutation_bits,
            std::max<size_t>(1, workers / 4u), false);
        const Wide mutation = whole + inner.scratch_extra_bytes;
        return mutation == plan.known_mutation_bytes &&
            inner.lanes == plan.inner_lanes &&
            Wide{plan.fixed_bytes} + plan.projected_buffers * mutation +
                plan.map_headroom_bytes == limit;
    };
    if (!check_streaming_projection(streaming_coalesced, streaming_limit,
            31, 1, false, 11, 65536, 16, 16)) {
        std::cerr << "streaming plan lost exact scratch/debt/alignment charges\n";
        return 1;
    }
    // Queued ordinals change the block's requirement header, not the number
    // of live producer buffers. Cover wide provenance, stable actions, a
    // non-round byte limit, the maximum task count, and a narrow source prefix.
    const auto queued_streaming = axiom::PlanStreamingRouteDomains(
        streaming_limit + 37, 128, 8, 8222, 2, true, 13, 65536, 6, 16, 16, true);
    const auto narrow_streaming = axiom::PlanStreamingRouteDomains(
        streaming_limit, 31, 8, 8220, 1, false, 11, 65536, 2, 2, 16, true);
    if (!check_streaming_projection(queued_streaming, streaming_limit + 37,
            128, 2, true, 13, 65536, 16, 16) ||
        narrow_streaming.domain_count == 0 || narrow_streaming.domain_count > 4 ||
        narrow_streaming.domain_bits > 2 || narrow_streaming.inner_lanes != 1) {
        std::cerr << "streaming plan exceeded a producer, byte, or chunk-prefix boundary\n";
        return 1;
    }
    // The 15B mixed workload reached a sparse widened destination where every
    // nominal packed-BPE batch exceeded the 8 MiB gate. Smaller complete
    // journal batches fit: that geometry must not abort a valid compaction.
    // Exercise both sides of the chunk-count transition, stable actions, and
    // different provenance widths without increasing the production budget.
    for (unsigned chunk_bits : {20u, 21u, 22u, 23u}) {
        for (bool stable : {false, true}) {
            for (size_t mask : {size_t{1}, size_t{2}}) {
                const uint64_t chunks = uint64_t{1} << chunk_bits;
                const auto plan = axiom::PlanStreamingRouteDomains(
                    streaming_limit, 15, 8, 8220, mask, stable, 11,
                    chunks, 6, chunk_bits, 24, true);
                if (!check_streaming_projection(plan, streaming_limit,
                        15, mask, stable, 11, chunks, chunk_bits, 24) ||
                    plan.known_mutation_bytes >= streaming_limit - plan.fixed_bytes) {
                    std::cerr << "fundable sparse destination rejected or consumed overlap headroom\n";
                    return 1;
                }
            }
        }
    }

    // Admission refusal is explicit and arithmetic cannot wrap into a cheap
    // plan. No partial journal or record buffer is created for these cases.
    if (axiom::PlanStreamingRouteDomains(128u << 10, 1, 1, 0, 1,
            false, 11, 65536, 6, 16, 16, true).domain_count != 0 ||
        axiom::PlanStreamingRouteDomains(UINT64_MAX, 128, 8, UINT64_MAX, 1,
            false, 11, 65536, 6, 16, 16, true).domain_count != 0 ||
        axiom::PlanStreamingRouteDomains(UINT64_MAX, SIZE_MAX, 8, 0, 1,
            false, 11, 65536, 6, 16, 16, true).domain_count != 0 ||
        axiom::PlanStreamingRouteDomains(UINT64_MAX, 128, 8, 0, SIZE_MAX,
            false, 11, 65536, 6, 16, 16, true).domain_count != 0 ||
        axiom::PlanStreamingRouteDomains(streaming_limit, 31, 8, 8220, 1,
            false, 11, 65535, 6, 16, 16, true).domain_count != 0 ||
        axiom::PlanStreamingRouteDomains(streaming_limit, 31, 8, 8220, 1,
            false, 11, 65536, 6, 5, 16, true).domain_count != 0) {
        std::cerr << "unfunded or overflowed streaming plan was admitted\n";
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
    if (pipeline.pending_tasks() != 0) {
        std::cerr << "empty pipeline reported pending route tasks\n";
        return 1;
    }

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
                if (pipeline.pending_tasks() != kWorkers) std::abort();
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
    if (pipeline.pending_tasks() != 0) {
        std::cerr << "completed chained work retained scheduling debt\n";
        return 1;
    }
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

    // Runtime expansion does not touch the preceding domain/buffer planner.
    // Reconstruct the measured 3.57M-record / 64-domain batch and include an
    // actual map-overlap charge before lending any spare bytes to children.
    constexpr uint64_t large_limit = 168089754;
    constexpr uint64_t large_fixed = 10755584;
    constexpr size_t large_count = 3572192;
    constexpr size_t large_block = 6448;
    constexpr uint64_t map_overlap = 32768;
    const uint64_t large_base = ((large_count * UINT64_C(10) + 4095) & ~UINT64_C(4095)) +
        axiom::TRLMap::PublishedRelocationScratchUpperBound(large_count, 2, false, true) +
        axiom::RouteDestinationDebtUpperBound(large_count, 8, 32768) + map_overlap;
    size_t ordinary_lanes = 0;
    const auto expanded_large = axiom::PlanStreamingRouteInnerParallel(
        large_base, large_limit - large_fixed, map_overlap, large_count, 2,
        large_block, 6, 16, 24, &ordinary_lanes);
    const auto ordinary_large = axiom::PlanExternalRouteInnerParallel(
        large_base, large_limit - large_fixed, map_overlap, large_count, 2,
        large_block, 6, 16, 6, false);
    const uint64_t ordinary_large_total = large_base +
        ordinary_large.scratch_extra_bytes + ordinary_large.map_extra_bytes;
    const uint64_t expanded_large_total = large_base +
        expanded_large.scratch_extra_bytes + expanded_large.map_extra_bytes;
    const uint64_t large_slots = (large_limit - large_fixed) / ordinary_large_total;
    if (ordinary_lanes != 4 || ordinary_large.lanes != 4 ||
        expanded_large.lanes != 8 || large_slots != 3 ||
        expanded_large.scratch_extra_bytes - ordinary_large.scratch_extra_bytes != 238432 ||
        expanded_large.map_extra_bytes - ordinary_large.map_extra_bytes != 4 * map_overlap ||
        expanded_large_total > (large_limit - large_fixed) / large_slots) {
        std::cerr << "large streaming batch did not fund eight lanes in its ordinary slots\n";
        return 1;
    }

    // Exact funding boundaries: an eighth lane never becomes a new hard
    // admission failure. One byte below its complete charge falls back to four;
    // still less slack falls back to two/one. Count and prefix are hard limits.
    constexpr uint64_t small_base = 1u << 20;
    constexpr size_t small_count = 80000;
    const auto small_four = axiom::PlanExternalRouteInnerParallel(
        small_base, 8u << 20, map_overlap, small_count, 2, large_block, 6, 16, 6, false);
    const auto small_eight = axiom::PlanExternalRouteInnerParallel(
        small_base, 8u << 20, map_overlap, small_count, 2, large_block, 6, 16, 8, false);
    const auto small_two = axiom::PlanExternalRouteInnerParallel(
        small_base, 8u << 20, map_overlap, small_count, 2, large_block, 6, 16, 2, false);
    const uint64_t four_total = small_base + small_four.scratch_extra_bytes + small_four.map_extra_bytes;
    const uint64_t eight_total = small_base + small_eight.scratch_extra_bytes + small_eight.map_extra_bytes;
    const uint64_t two_total = small_base + small_two.scratch_extra_bytes + small_two.map_extra_bytes;
    auto small_plan = [&](uint64_t available, size_t count = 80000,
                          unsigned prefix = 16, size_t workers = 24) {
        return axiom::PlanStreamingRouteInnerParallel(
            small_base, available, map_overlap, count, 2, large_block, 6, prefix, workers);
    };
    if (small_four.lanes != 4 || small_eight.lanes != 8 || small_two.lanes != 2 ||
        small_plan(eight_total).lanes != 8 ||
        small_plan(eight_total - 1).lanes != 4 ||
        small_plan(four_total).lanes != 4 ||
        small_plan(four_total - 1).lanes != 2 ||
        small_plan(two_total).lanes != 2 ||
        small_plan(two_total - 1).lanes != 1 ||
        small_plan(small_base).lanes != 1 ||
        small_plan(eight_total, 8 * large_block - 1).lanes != 4 ||
        small_plan(eight_total, 2 * large_block).lanes != 2 ||
        small_plan(eight_total, large_block - 1).lanes != 1 ||
        small_plan(eight_total, 0).lanes != 1 ||
        small_plan(eight_total, small_count, 7).lanes != 2 ||
        small_plan(eight_total, small_count, 6).lanes != 1 ||
        small_plan(eight_total, small_count, 16, 16).lanes != 4 ||
        small_plan(eight_total, small_count, 16, 0).lanes != 1 ||
        small_plan(eight_total, small_count, 16, 1).lanes != 1) {
        std::cerr << "streaming expansion exceeded an exact byte/count/prefix boundary\n";
        return 1;
    }

    // Six or more small tail buffers already fit, even though the historical
    // nominal projection targets four. An artificial four-slot cap would spend
    // their credits. Repeated runtime admissions must preserve EVERY equal-cost
    // ordinary slot, with and without enough aggregate margin for expansion.
    for (uint64_t slots : {UINT64_C(1), UINT64_C(3), UINT64_C(4), UINT64_C(6),
                           UINT64_C(12), UINT64_C(64)}) {
        for (bool room_for_expansion : {false, true}) {
            const uint64_t initial = slots * (room_for_expansion ? eight_total : four_total);
            const uint64_t originally_fundable = initial / four_total;
            uint64_t available = initial;
            for (uint64_t admitted = 0; admitted < originally_fundable; ++admitted) {
                size_t baseline = 0;
                const auto plan = axiom::PlanStreamingRouteInnerParallel(
                    small_base, available, map_overlap, small_count, 2,
                    large_block, 6, 16, 24, &baseline);
                const uint64_t charge = small_base + plan.scratch_extra_bytes + plan.map_extra_bytes;
                if (baseline != 4 || plan.lanes < 4 || charge > available ||
                    charge > available / (available / four_total) ||
                    (!room_for_expansion && plan.lanes != 4)) {
                    std::cerr << "streaming expansion stole an ordinary tail-buffer slot\n";
                    return 1;
                }
                available -= charge;
            }
        }
    }
    // In particular, six exactly funded ordinary buffers must stay at four
    // lanes although a capped-four envelope would incorrectly permit eight.
    if (small_plan(6 * four_total).lanes != 4) {
        std::cerr << "streaming expansion capped the ordinary slot count at four\n";
        return 1;
    }

    // Zero/invalid bases and saturated arithmetic remain harmless, with the
    // same single-lane fallback as the existing helper. Huge worker inputs
    // cannot overflow power-of-two rounding or exceed the eight-bit partition.
    for (uint64_t base : {UINT64_C(0), UINT64_C(1), UINT64_C(1048576), UINT64_MAX}) {
        for (uint64_t available : {UINT64_C(0), UINT64_C(1048576), UINT64_MAX}) {
            for (uint64_t map : {UINT64_C(0), UINT64_C(32768), UINT64_MAX}) {
                const auto plan = axiom::PlanStreamingRouteInnerParallel(
                    base, available, map, SIZE_MAX, 2, 1, 6, 16, SIZE_MAX);
                if (plan.lanes == 0 || plan.lanes > 256 ||
                    (plan.lanes & (plan.lanes - 1)) != 0 ||
                    (base > available && (plan.scratch_extra_bytes != 0 || plan.map_extra_bytes != 0)) ||
                    (base <= available && (plan.scratch_extra_bytes > available - base ||
                        plan.map_extra_bytes > available - base - plan.scratch_extra_bytes))) {
                    std::cerr << "streaming expansion overflowed its byte or lane bound\n";
                    return 1;
                }
            }
        }
    }
    if (axiom::PlanStreamingRouteInnerParallel(small_base, 8u << 20, map_overlap,
            small_count, 2, 0, 6, 16, 24).lanes != 1 ||
        axiom::PlanStreamingRouteInnerParallel(small_base, 8u << 20, map_overlap,
            small_count, SIZE_MAX, large_block, 6, 16, 24).lanes != 1 ||
        axiom::PlanStreamingRouteInnerParallel(small_base, 8u << 20, map_overlap,
            small_count, 2, large_block, 6, 64, 24).lanes != 1) {
        std::cerr << "streaming expansion accepted an invalid planner shape\n";
        return 1;
    }

    // Elastic width uses V23's already-funded eight-lane plan as its baseline.
    // Three such batches cover 24 workers; one/two ready or memory-fundable
    // batches may expose sixteen children each without acquiring more threads
    // or taking the byte credit of any equal-sized V23 peer.
    const auto large_sixteen = axiom::PlanExternalRouteInnerParallel(
        large_base, large_limit - large_fixed, map_overlap, large_count, 2,
        large_block, 6, 16, 16, false);
    const uint64_t sixteen_total = large_base + large_sixteen.scratch_extra_bytes +
        large_sixteen.map_extra_bytes;
    auto elastic_large = [&](uint64_t available, size_t active, size_t ready,
                             size_t count = 3572192, unsigned prefix = 16) {
        return axiom::PlanElasticStreamingRouteInnerParallel(
            large_base, available, map_overlap, count, 2, large_block, 6,
            prefix, 24, active, ready);
    };
    if (large_sixteen.lanes != 16 ||
        large_sixteen.scratch_extra_bytes - expanded_large.scratch_extra_bytes != 476864 ||
        large_sixteen.map_extra_bytes - expanded_large.map_extra_bytes != 8 * map_overlap ||
        elastic_large(large_limit - large_fixed, 0, 1).lanes != 16 ||
        elastic_large(large_limit - large_fixed, 0, 2).lanes != 16 ||
        elastic_large(large_limit - large_fixed, 1, 1).lanes != 16 ||
        elastic_large(large_limit - large_fixed, 0, 3).lanes != 8 ||
        elastic_large(large_limit - large_fixed, 2, 1).lanes != 8 ||
        elastic_large(large_limit - large_fixed, 1, 2).lanes != 8 ||
        elastic_large(large_limit - large_fixed, 0, 0).lanes != 8 ||
        elastic_large(large_limit - large_fixed, SIZE_MAX, SIZE_MAX).lanes != 8 ||
        elastic_large(sixteen_total, 0, SIZE_MAX).lanes != 16 ||
        elastic_large(2 * sixteen_total, 0, SIZE_MAX).lanes != 16 ||
        elastic_large(3 * sixteen_total, 0, SIZE_MAX).lanes != 8 ||
        elastic_large(sixteen_total - 1, 0, 1).lanes != 8 ||
        elastic_large(sixteen_total, 0, 1, 16 * large_block - 1).lanes != 8 ||
        elastic_large(sixteen_total, 0, 1, large_count, 9).lanes != 8 ||
        elastic_large(sixteen_total, 0, 1, large_count, 8).lanes != 4 ||
        elastic_large(sixteen_total, 0, 1, large_count, 7).lanes != 2 ||
        elastic_large(sixteen_total, 0, 1, large_count, 6).lanes != 1) {
        std::cerr << "elastic streaming width ignored ready, funded, or geometry limits\n";
        return 1;
    }
    for (uint64_t slots : {UINT64_C(1), UINT64_C(2), UINT64_C(3), UINT64_C(6), UINT64_C(12)}) {
        for (bool extra_room : {false, true}) {
            const uint64_t available = slots * (extra_room ? sixteen_total : expanded_large_total);
            const auto baseline = axiom::PlanStreamingRouteInnerParallel(
                large_base, available, map_overlap, large_count, 2, large_block, 6, 16, 24);
            const uint64_t baseline_total = large_base + baseline.scratch_extra_bytes + baseline.map_extra_bytes;
            const uint64_t fundable = available / baseline_total;
            for (size_t ready : {size_t{1}, size_t{2}, SIZE_MAX}) {
                const auto plan = elastic_large(available, 0, ready);
                const uint64_t charge = large_base + plan.scratch_extra_bytes + plan.map_extra_bytes;
                if (plan.lanes < baseline.lanes || charge > available / fundable ||
                    (!extra_room && plan.lanes != baseline.lanes)) {
                    std::cerr << "elastic width spent a V23 equal-sized admission slot\n";
                    return 1;
                }
            }
        }
    }
    for (size_t active : {size_t{0}, size_t{1}, SIZE_MAX}) {
        for (size_t ready : {size_t{0}, size_t{1}, SIZE_MAX}) {
            for (uint64_t base : {UINT64_C(0), UINT64_C(1048576), UINT64_MAX}) {
                for (uint64_t available : {UINT64_C(0), UINT64_C(1048576), UINT64_MAX}) {
                    const auto baseline = axiom::PlanStreamingRouteInnerParallel(
                        base, available, UINT64_MAX, SIZE_MAX, 2, 1, 6, 16, 24);
                    const auto plan = axiom::PlanElasticStreamingRouteInnerParallel(
                        base, available, UINT64_MAX, SIZE_MAX, 2, 1, 6, 16, 24, active, ready);
                    if (plan.lanes != baseline.lanes ||
                        plan.scratch_extra_bytes != baseline.scratch_extra_bytes ||
                        plan.map_extra_bytes != baseline.map_extra_bytes) {
                        std::cerr << "elastic streaming fallback overflowed saturated inputs\n";
                        return 1;
                    }
                }
            }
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

    // Three eight-lane parents or one/two elastic sixteen-lane parents expose
    // disjoint work; even 32 runnable children use only the existing 24 physical
    // workers. Rendezvous
    // enough children to cover overlapping parents, allowing one waiting
    // physical worker per parent whose children other workers already claimed.
    // Verify exact execution and that a child exception cannot release its
    // parent early, without inventing a new all-children-at-once dependency.
    for (size_t child_lanes : {size_t{8}, size_t{16}}) {
      for (size_t parent_count : {size_t{1}, size_t{2}, size_t{3}, size_t{4}}) {
        if ((child_lanes == 8 && parent_count < 3) ||
            (child_lanes == 16 && parent_count > 2)) continue;
        for (bool fail_child : {false, true}) {
            axiom::CompactionRoutePipeline expanded_pool(24);
            auto parents = expanded_pool.CreateBatch();
            std::mutex gate_mutex;
            std::condition_variable gate_cv;
            size_t parents_ready = 0;
            size_t children_ready = 0;
            bool release_children = false;
            std::array<std::atomic<unsigned>, 32> seen{};
            std::atomic<size_t> joined{0};
            for (size_t parent = 0; parent < parent_count; ++parent) {
                expanded_pool.Submit(parents, [&, parent] {
                    {
                        std::unique_lock<std::mutex> lock(gate_mutex);
                        if (++parents_ready == parent_count) gate_cv.notify_all();
                        else if (!gate_cv.wait_for(lock, std::chrono::seconds(10),
                                     [&] { return parents_ready == parent_count; }))
                            throw std::runtime_error("expanded parents failed to start");
                    }
                    bool failed = false;
                    try {
                        expanded_pool.RunCooperatively(child_lanes, [&](size_t child) {
                            seen[parent * child_lanes + child].fetch_add(1, std::memory_order_relaxed);
                            {
                                std::unique_lock<std::mutex> lock(gate_mutex);
                                if (++children_ready == std::min(
                                        parent_count * child_lanes, 24 - parent_count)) {
                                    release_children = true;
                                    gate_cv.notify_all();
                                } else if (!gate_cv.wait_for(lock, std::chrono::seconds(10),
                                               [&] { return release_children; })) {
                                    release_children = true;
                                    gate_cv.notify_all();
                                    throw std::runtime_error("expanded child occupancy timed out");
                                }
                            }
                            if (fail_child && parent == 0 && child == 3)
                                throw std::runtime_error("injected eight-lane child failure");
                        });
                    } catch (const std::runtime_error&) {
                        failed = true;
                    }
                    if (failed != (fail_child && parent == 0))
                        throw std::runtime_error("expanded parent failure mismatch");
                    for (size_t child = 0; child < child_lanes; ++child)
                        if (seen[parent * child_lanes + child].load() != 1)
                            throw std::runtime_error("expanded parent did not join every child");
                    joined.fetch_add(1, std::memory_order_relaxed);
                });
            }
            expanded_pool.Wait(parents);
            const auto stats = expanded_pool.GetStats();
            if (joined.load() != parent_count || stats.workers != 24 ||
                stats.peak_active > 24 || stats.active != 0 ||
                stats.submitted != stats.completed) {
                std::cerr << "expanded routing changed the physical worker or lifetime bound\n";
                return 1;
            }
        }
      }
    }
    std::cout << "bounded inner parallelism and saturated-pool joins passed\n";
    return 0;
}
