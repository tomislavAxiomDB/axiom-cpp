#ifndef DATABASE_H
#define DATABASE_H

// Verify build only: every snapshot Get and every MultiGet key is also read with
// the pre-localization in-flight-output resolution and must agree.
#ifndef AXIOM_MERGE_LOCALIZE_VERIFY
#define AXIOM_MERGE_LOCALIZE_VERIFY 0
#endif

#include <cstdint>
#include "storage_io.h"
#include "physical_run_lifetime.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstddef>
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <queue>
#include <deque>
#include <thread>
#include <atomic>
#include <system_error>
#include "hazard_slot_domain.h"
#include "hazard_snapshot.h"
#include "write_sequence_domain.h"
#include "write_publication_epoch.h"
#include "snapshot_registry.h"
#include "snapshot_mutation_gate.h"
#include "axiom/status.h"
#include "axiom/options.h"
#include "axiom/logger.h"
#include "axiom/iterator.h"
#include "axiom/slice.h"
#include "io_account.h"
#include "io_retry.h"
#include "memtable.h"
#include "flush.h"
#include "flush_service_rate.h"
#include "scan_fold_policy.h"
#include "scan_compaction_pressure.h"
#include "scan_fold_planner.h"
#include "wal.h"
#include "wal_flush_coverage.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "caller_slack.h"
#include "batched_write_pacer.h"
#include "trl_map.h"
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <functional>
#include <iostream>
#include <sstream>
#include <condition_variable>
#include <exception>
#include "absl/container/btree_map.h"
#include "absl/container/inlined_vector.h"
#include "absl/container/flat_hash_map.h"
#include "shared_page_cache.h"
#include "pipeline_cache_policy.h"

namespace axiom {
struct PreparedExternalRun;
struct CheckpointImage;

class FlushSortExecutor;
class CompactionExecutor;
class WriteBatch;
class FileNumberAllocator;
class MergeOperatorRegistry;
class CompactionFilterRegistry;

// Fixed-point denominator for the L0 admission curve. If x is the fractional
// count of live generations and F is the full-speed count, admission is
// min(1, 1 / (x - F)). Thus generation F+1 still runs at full speed, then the
// rate falls continuously rather than at whole-generation boundaries.
inline uint64_t L0AdmissionDivisorMilli(
    size_t logical_runs,
    uint32_t runs_per_generation,
    uint32_t full_speed_generations) {
    if (runs_per_generation == 0) return 1000;
    const __uint128_t full_runs =
        static_cast<__uint128_t>(full_speed_generations) *
        runs_per_generation;
    if (logical_runs <= full_runs) return 1000;
    const __uint128_t scaled =
        (static_cast<__uint128_t>(logical_runs) - full_runs) * 1000u /
        runs_per_generation;
    if (scaled <= 1000u) return 1000;
    return scaled > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(scaled);
}

// Configuration options for the database
struct DatabaseConfig {
    // Runtime-only sink ownership. No files are derived from data_directory.
    std::shared_ptr<Logger> logger;
    // Explicit diagnostic policy, immutable after open and never persisted.
    // Normal invariant failures report corruption through terminal cleanup.
    bool abort_on_invariant_violation = false;
    std::shared_ptr<MergeOperatorRegistry> merge_operators;
    std::shared_ptr<CompactionFilterRegistry> compaction_filters;
    std::map<std::string, uint64_t> ttl_seconds;
    // Internal public-facade key-space marker. The frozen adapter uses plain
    // keys; opening a prefixed database through that interface fails closed.
    bool column_family_key_space = false;
    bool create_if_missing = true;
    bool error_if_exists = false;
    // New writes carry type/sequence; legacy runs remain readable. Setting 1
    // is a compatibility fixture mode and does not support Delete/empty keys.
    uint32_t record_format_version = kTypedRecordFormat;
    // Initial number of memtables per MemtableSet. Each is its own shared_mutex
    // + arena + map. Writer-affine leases keep a shard core-local within one
    // generation, and the generation-boundary controller can resize the next
    // set to the observed writer population without changing aggregate bytes.
    //
    // 0 = AUTO: resolved at construction to clamp(hardware_concurrency, 2, 16).
    //
    // Measured (8 vCPU, 8 churn writers, 50M load + 60M fixed-keyspace overwrite):
    //   shards:        2         4         8        16
    //   churn ops/s:   585,760   837,333   985,739  ~520,000
    //   put p50:       1.28us    1.15us    1.02us
    //   put p99.9:     1.84ms    0.85ms    0.59ms
    // +68% from 2 to 8, monotone in both throughput and latency tail, then it REVERSES
    // past 8 because with 8 writers there is already one shard per writer and no
    // contention left to relieve -- only the cost of ever-smaller memtables. So the rule
    // is shards >= concurrent writers, and nothing beyond that. hardware_concurrency is
    // the proxy for writer count, since active writers cannot usefully exceed cores.
    //
    // A perf profile of the churn phase before this change put 24.64% of all on-CPU time
    // in pthread_rwlock_wrlock, with the callchain 100% Database::Put -> Memtable::Put,
    // while the device sat at 48-52% utilisation and cores at 5.01 of 8. Neither resource
    // was saturated; the ceiling was this lock.
    size_t num_memtables = 0;

    // Adapt successor-generation shard count to observed writers. Growth is
    // immediate; shrink requires two confirming generations. A live set is
    // never resized. Disable for fixed-geometry experiments.
    bool adaptive_memtable_shards = true;
    
    // Maximum size per memtable (default: 64 MiB)
    size_t max_memtable_size = 64 * 1024 * 1024;

    // Hard aggregate budget for active + immutable MemtableSets, including
    // arena allocation, record blocks, fixed slots/directories and the flush
    // snapshot (reserved at insert time). Zero preserves legacy payload-only
    // sizing. When set, recycler caches are disabled so they cannot sit outside
    // the bound. Each live set reserves its physical cap up front. New sets aim
    // for the configured logical set size, shrink to the unreserved headroom,
    // and block only when less than one viable minimum remains. This avoids the
    // old worst-case equal split, which made every batch small even while most
    // immutable slots were empty.
    size_t memtable_pipeline_budget_bytes = 0;

    // Hard combined ceiling for memtable reservations plus admitted resident
    // compaction workspace. Zero disables compaction admission and preserves
    // the memtable-only behavior. When set, it must be at least
    // memtable_pipeline_budget_bytes; their difference is non-borrowable fold
    // headroom, so a tier-making compaction can never wait for the memtables it
    // is responsible for draining.
    size_t resident_pipeline_budget_bytes = 0;

    // Expected encoded bytes per distinct entry, used only to right-size the
    // fixed lock-free slot array. It is not a correctness limit: if entries are
    // smaller than the hint, occupancy reaches 70% first and safely rotates the
    // set. 32 preserves the conservative generic behavior; known workloads
    // should set their actual encoded size to avoid mostly-empty pointer arrays.
    size_t memtable_expected_entry_bytes = 32;

    // Optional adaptive-growth ceiling per memtable shard. Zero preserves the
    // historical 4 GiB aggregate ceiling.
    size_t max_adaptive_memtable_size = 0;

    // Write backpressure (RocksDB-style slowdown/stop), bounding all immutable
    // MemtableSets so a write burst can never retain unbounded memory.  This
    // MUST include sets already popped by flush workers: each remains fully
    // resident and gains a sorted-snapshot sidecar until its flush publishes.
    // Counting only flush_queue_ allowed 8 flushing + 4 queued + 1 active
    // 1-GiB sets at 100M (13.0-GiB measured peak) despite a nominal 4-set cap.
    //   - At >= slowdown sets: each Put is paced to delayed_write_bytes_per_sec.
    //   - At >= stop sets: Put blocks until the flush workers drain below.
    // 0 disables the respective trigger.
    size_t flush_backlog_slowdown_sets = 2;
    size_t flush_backlog_stop_sets = 4;
    // Hard Rocks-style generation bound. Writers may keep filling the active
    // set while this many immutable sets flush, but a full active set cannot
    // rotate until an immutable slot is free. Unlike per-Put stop pressure,
    // this preserves overlap without admitting another complete generation.
    size_t max_immutable_memtable_sets = 1;

    // RUN-COUNT BACKPRESSURE: writers must not outpace COMPACTION, only flushes.
    //
    // flush_backlog_* above bounds memtables awaiting flush, and nothing else. Flush
    // threads then emit L0 runs at will, so the flush queue drains, writers unblock, and
    // compaction debt grows without limit -- observed at t0:17/4, seventeen complete runs
    // against a merge trigger of four. The consequence is that a "throughput" measurement
    // is really a measurement of how fast writers can outrun compaction, with the deferred
    // work reappearing later as a multi-minute drain (3.9s to 142.4s observed across
    // near-identical configs). RocksDB gates on level0_slowdown_writes_trigger /
    // level0_stop_writes_trigger for exactly this reason.
    //
    // HARD INVARIANT (author, 2026-07-26): NO TIER MAY EVER EXCEED ITS OWN K.
    // runs <= k_tier at all times. This is not a tuning target -- a tier holding more
    // runs than its merge trigger IS deferred work, and deferred work is what turns a
    // throughput number into a loan against a later drain.
    //
    // Expressed as PERCENT OF THE TIER'S OWN TRIGGER (100 == exactly at k), so it
    // scales with fanout rather than being an absolute run count:
    //   >= slowdown_pct : pace writes through the token bucket
    //   >= stop_pct     : block until compaction pulls the tier back down
    // stop_pct is 100 BY THE INVARIANT and should not be raised. Raising it above 100
    // re-permits standing debt, which is what the previous mult-based form did: it
    // computed pressure = (runs*100/k)/slowdown_mult with stop at pressure 200, placing
    // stop at 2*slowdown_mult*k -- 4k with the old default of 2, i.e. sixteen runs
    // against a trigger of four. MEASURED consequence at those defaults: only 1.05M of
    // 60M puts (1.75%) ever saw backpressure, tiers sat at 1.5-2x trigger for the whole
    // churn phase, and 6.8 GB of un-compacted redundancy (15.1 GB -> 8.3 GB) surfaced as
    // a 33.7s trailing drain. Note also that the old tier_runs_stop_mult was DEAD for
    // this term -- pressure was derived from slowdown_mult alone.
    //
    // BOTH THRESHOLDS ARE STRUCTURAL, so there are no knobs for them:
    //   pace at k          -- the tier is mergeable (k_l0 / k_general below)
    //   stop at TierHardCap -- the tier's BUCKET-ID SPACE is exhausted
    // The stop bound is not a policy choice: every physical run holds one id from the
    // tier's range, and that range is what the TRLMap level's valueBits names, so a run
    // beyond it cannot be addressed at all. The constructor sizes those ranges as
    // s0 = k_l0 and s = k_general -- K_t exactly, no multiplier -- so the cap, the merge
    // trigger and the routing range are the same number.
    //
    // Pacing is advisory (a token bucket cannot bound anything by itself); the cap is
    // ENFORCED at run creation, where a new run is refused entry to a full tier. See
    // TierHardCap / TierHasRoomFor and the flush and merge-output gates.
    size_t delayed_write_bytes_per_sec = 32u * 1024 * 1024;

    // Independently live L0 generations. Each owns exactly k_l0 bucket IDs
    // and a separate routing level, so headroom does not widen L0 values.
    uint32_t l0_max_generations = 4;

    // Initial generations admitted without L0-debt pacing. Above this point,
    // admission follows min(1, 1 / (x - full_speed_generations)), where x is
    // fractional L0 occupancy in generations. The separate maximum above is
    // still the structural hard stop. Values at or above the maximum disable
    // the inverse portion while retaining that stop.
    uint32_t l0_full_speed_generations = 2;

    // FUSED-L0-DISABLED (2026-11-03): the experiment below is commented out in
    // src/database.cpp and opening with true is rejected. No production
    // profile enabled it; the field stays so configuration lines and recorded
    // profiles (fused_l0_promotion=0) are unchanged.
    // When an oldest L0 generation can be completed by bounded immutable
    // MemtableSets, merge its existing disk runs and those sealed sets
    // directly into tier 1. This is the original memory-to-tier1 fusion
    // experiment. It moves compaction onto the foreground path and is kept
    // only as an explicit experiment, not as the normal policy.
    bool fused_l0_promotion = false;

    // Coalesce consecutive sealed MemtableSets into one physical L0 run.
    // Unlike fused_l0_promotion, this reads no existing disk run and remains
    // an ordinary L0 flush/publication. Experimental and default-off: with a
    // tight pipeline budget, waiting for a second set coarsens memory release
    // enough to stall creation of the next active generation.
    bool coalesced_l0_flush = false;

    // Skip the WAL entirely (durability = flush only). For benchmarking the
    // write path's scaling without WAL serialization; also legitimate for
    // bulk loads that re-run on failure.
    bool disable_wal = false;
    
    // Number of pages to accumulate before flushing buffer (default: 16)
    // Must be a power of 2, divisible by 8, and divide evenly into 16384
    size_t pages_before_flush = 16;

    // Keep any encoded record that fits in one page wholly within that page.
    // When the remaining payload is too small, the writer leaves the zeroed
    // tail as the existing length-0-key padding sentinel and starts the record
    // on the next page. Oversized records retain the continuation format.
    // Readers accept both layouts, so a database may contain mixed runs.
    bool align_small_records = false;

    // Fixed-budget in-memory cache of 4 KiB SSTable pages for Get and Scan
    // (include/page_cache.h). 0 = off, the default. Compaction reads bypass it.
    // A comparison instrument as much as a feature: it lets Axiom be compared
    // with engines that cache data (SplinterDB's buffer pool) at equal memory;
    // report it in every result that uses it. Bound is this config value;
    // nothing about it scales with item count.
    size_t page_cache_bytes = 0;

    // Optional elastic cache funded ONLY by unreserved memtable pipeline
    // capacity. page_cache_bytes remains the separately funded, obligatory
    // floor. Requires a nonzero memtable_pipeline_budget_bytes; fold workspace
    // and existing live-set promises are never borrowed. Off preserves legacy
    // fixed-cache behavior and creates no cache-management thread.
    bool page_cache_share_pipeline = false;

    // Opt-in alternative to the legacy idle-tail flush. Retain only a partial
    // active set whose full reservation leaves one viable successor available.
    // Already sealed work always drains; normal rotation/ForceFlush/Shutdown
    // retain their existing authority. This does not change cache granularity.
    PipelineCachePolicy::IdleTailPolicy page_cache_idle_tail_policy =
        PipelineCachePolicy::IdleTailPolicy::kDrain;
    
    // Number of valid pages per chunk for fence pointer indexing (default: 1024)
    size_t chunk_num_pages = 1024;
    
    // Zstd compression level for chunk separators (default: 3, range: 1-22)
    int zstd_compression_level = 3;
    
    // Base directory for storing data files
    std::string data_directory = "./data";
    // Directory is the unchanged default. Pool backends require an explicitly
    // prepared volume; Database never formats or truncates the backing target.
    storage::Options storage;
    
    // Number of background flush threads
    size_t num_flush_threads = 1;

    // Fixed database-wide worker pool for sorting sealed memtable shards before
    // their k-way merge. This is separate from num_flush_threads: flush workers
    // own run creation and I/O, while these workers parallelize only the
    // independent CPU-bound shard sorts. A shared pool bounds total concurrency
    // even when several immutable sets flush at once.
    //
    // 0 = AUTO: min(num_memtables, clamp(hardware_concurrency / 4, 1, 8)).
    size_t num_flush_sort_threads = 0;
    
    // Number of background compaction threads (used with flush threads for TRLMap
    // persistence semaphore count).
    //
    // 0 = AUTO: resolved at construction to clamp(hardware_concurrency/2, 1, 8).
    // This used to default to 0 meaning literally NO background compaction threads --
    // Database's constructor loops num_compaction_threads times with no fallback, so an
    // embedder using a default DatabaseConfig in size-tiered mode got no background
    // compaction at all and unbounded tier growth. The benchmark harness masked it by
    // always passing 1, which is why every steady-state measurement in this project
    // until now ran with ONE merge thread against twenty flushers.
    //
    // Measured on an 8-vCPU box (50M load + 60M fixed-keyspace overwrite, sustainable
    // ops/s over churn+drain, one run per arm):
    //     threads:  1        2        4        8
    //     ops/s:    280,147  460,532  499,010  460,656
    // ...i.e. +78% from 1 to 4, essentially all of it in the drain (112.0s -> 3.9s),
    // and a regression at 8 consistent with oversubscription on 8 vCPUs. Hence
    // cores/2, capped at 8 because past 4 was already turning down here and larger
    // core counts are unmeasured.
    //
    // Set explicitly to any nonzero value to override. There is no longer a way to run
    // size-tiered mode with zero background compaction threads, which was never a
    // sensible configuration -- drive Compact() directly if you need manual control.
    size_t num_compaction_threads = 0;

    // P-way partitioned merges: each merge splits its key range across P
    // concurrent workers writing one output run (docs/partitioned_merges.md).
    // 1 = classic single-threaded merge.
    //
    // DEFAULT 2, from the D18 anchored sweep (2026-07-28, 100M keys, 8 writers,
    // anchors within 0.5%): P=2 cut the deepest merge bodies ~35% and bought
    // +8.4% churn with bit-identical routing structure (verified: P=1/2/4 all
    // produce the same tree, FPR counts equal to the last digit) and zero
    // unpartitioned-retry fallbacks. P=4 gave part of the gain back -- past
    // P=2 the merge's long pole is the SERIAL route-flip sweep (sweep+del,
    // measured up to 72s of a 108s deep merge), so extra partitions shorten a
    // phase that no longer bounds the merge; 4 compaction threads on 8 cores
    // was net negative (-2.5%, writer starvation). Raise beyond 2 only with
    // more cores AND a parallelized sweep.
    int merge_partitions = 4;
    
    // WAL configuration
    // Maximum bytes before flushing WAL buffer (default: 64KB)
    // RocksDB uses up to 1MB, but 64KB is a good starting point
    size_t wal_max_bytes_threshold = 64 * 1024;
    
    // Maximum number of entries before flushing WAL buffer (default: 1000)
    size_t wal_max_entries_threshold = 1000;
    
    // TRLMap parameters (used when constructing the in-DB TRLMap)
    // Bit space size = 2^trlmap_bit_space_power (default: 24)
    int trlmap_bit_space_power = 24;
    // Lookahead bits (default: 8)
    int trlmap_lookahead_bits = 8;
    // Value bits per entry (default: 8). Drives both TRLMap key->bucket value width and bucket ID
    // allocator: valid bucket numbers are 0..(2^trlmap_value_bits - 1).
    // Only used when num_tiers == 1; tiered mode derives per-level value bits from tier sizes.
    int trlmap_value_bits = 8;

    // Size-tiered compaction. false keeps the legacy single-level layout (no tiering, no
    // compaction scheduling). When true, L0 flushes fill tier 0 and a full graded tier
    // merges into the next logical tier. The last logical tier is a stable singleton
    // bottom: it keeps a zero-bit route identity while physical bottom generations
    // alternate underneath it. When that bottom owns at least 3/4 of durable routes at
    // its next fold boundary, a new graded tier is inserted immediately above it.
    // Thus depth grows structurally as 8,4,2,1 -> 8,8,4,2,1 instead of rewriting the
    // ever-larger bottom for every fixed-size incoming cohort.
    //
    // Each graded tier physically reserves k_general IDs, but its current routable
    // window and merge trigger are K_t (2, 4, then k_general by distance from the
    // bottom). A tier widens that window only after a whole-tier merge empties it.
    // Tier membership remains implicit in the bucket ID; the logical tier-range vector
    // records the non-positional order introduced by inserting above the stable bottom.
    //
    // There is deliberately NO live-run headroom multiplier. The full cap reservation
    // exists only so a future 2->4->8 regrade does not move IDs; allocation remains
    // restricted to the current K_t window, so estimates and live capacity agree.
    //
    // Consequences that follow from K_t alone, with nothing else to tune:
    //   valueBits  = ceil(log2(K_t))       -- 3 bits at K_t = 8
    //   fanout     = K_t                   -- so WA = 1 + log_{K_t}(N/M)
    //   merge fires when the tier is FULL, and consumes all K_t runs
    //   num_flush_threads <= k_l0, because every in-flight flush holds one of tier 0's
    //     ids; asking for more flush parallelism than tier 0 has ids is unsatisfiable
    //     (it was 20 flushers against an 8-id tier, which is what inflated s0 to 28 and
    //     cost L0 a 5th value bit).
    // Every tier's TRLMap level starts at the same bit_space_power/lookahead_bits;
    // load-driven widening sizes each level at runtime.
    bool size_tiered = false;
    // Opt-in on-disk format: ordinary graded ...8,4,2 tiers, with no stable
    // singleton bottom. Full ultimate cohorts promote to a newly appended
    // tier; only emptied predecessors widen their reserved routing windows.
    // Must match the creation mode on reopen. Does not change fingerprint K.
    bool rolling_bottom = false;
    // Opt-in local correction in the original graded-bottom-v1 layout: a
    // >=4x incoming disk cohort absorbs the sole small bottom resident using
    // the free second value. No logical level rotation or value-bit growth.
    bool rolling_oversized_fold = false;
    uint32_t k_l0 = 8;        // logical L0 generation: ids == merge trigger
    uint32_t k_general = 8;   // CAP on deeper K_t; graded tiers never exceed it

    // GRADED RUN COUNTS: K_t grades by DISTANCE FROM THE DEEPEST tier -- the deepest
    // holds 2 runs, the one above it 4, and everything above that k_general. The
    // schedule therefore GROWS with the tree instead of sitting at a fixed depth:
    //     3 tiers -> 8,4,2     4 tiers -> 8,8,4,2     5 tiers -> 8,8,8,4,2
    // Tier 0 always keeps k_l0, so the flush-parallelism clamp has a single owner.
    //
    // WHY, and it is a reason that does not exist for Bloom-filtered LSMs. In a
    // maplet the value field names a run WITHIN a level, so
    // valueBits = ceil(log2(K_t)) -- the run count per level IS a filter-memory
    // parameter. Capacity is geometric in depth, so the deepest levels hold almost
    // all the data: with this schedule the bottom two levels hold ~91% and the
    // bottom three ~99%. Giving those levels the FEWEST runs therefore puts the
    // narrowest value field where nearly every entry is.
    //   uniform K_t=8        3.000 bits/entry, entry-weighted
    //   graded [.,.,8,4,2]   1.478 bits/entry
    // The 1.52 bits go to fingerprint instead: ~2.87x better FPR at identical
    // total memory. The weighting is a fixed point -- 1.462/1.476/1.478/1.478 at
    // 3/4/5/6 levels -- because it is set by the bottom three levels alone, so it
    // does not decay as the database grows.
    //
    // COST: a graded tree holds less per level count (3.29 TiB at 6 levels vs
    // 18.29 TiB uniform), so it needs one more level for a given volume. The stable
    // bottom is rewritten at fold boundaries, but the 3/4 ownership trigger deepens
    // before those rewrites can continue against an unboundedly larger resident run.
    //
    // GRADED FROM THE BOTTOM, NOT FROM A FIXED ANCHOR DEPTH. K_t is a tier's capacity
    // in runs, so whichever tier is graded to 2 fills and spills immediately and can
    // never be the level that ACCUMULATES. Anchor the schedule to a fixed depth and the
    // accumulator ends up wherever K_t happens to be large, which is outside the graded
    // region entirely: measured as the graded level sitting EMPTY (n=0) while a k=8 tier
    // below it held 56M of 81M entries, with the extra levels' chunk tables (sized by
    // slot count, not entries) costing more than the value field saved. Grading by
    // distance from the bottom keeps the narrowest field on the accumulator, which is
    // the entire point.
    //
    // RE-GRADING MOVES NO IDS, which is what makes it safe. Every graded tier's
    // bucket-id range is sized to the CAP (k_general) and only its low K_t ids
    // are handed out. A new tier is appended physically but inserted logically
    // immediately above the stable bottom. Existing tiers widen their allocation
    // window only after their next whole-tier merge has emptied them, producing
    // the cascade 8,4,2,1 -> 8,8,4,2,1 without repacking a live large level.
    // The bottom keeps its original singleton routing identity and zero-bit value
    // field for its entire lifetime.
    // FIXED-SIZE L0 RUNS. When true, a memtable set is exactly
    // num_memtables * max_memtable_size and never scales with the database.
    //
    // WHY IT MATTERS FOR THE LEVEL GEOMETRY. AdaptiveSetBytes sizes the set as
    // sqrt(disk_bytes * 2MB) capped at 512MB, so L0 runs GROW as the database grows and
    // every level inherits that growth (run(t+1) = K_t * run(t)). The relation "a level's
    // run is K_t times the level above" then only holds for runs created at the same
    // moment: a run's size records WHEN it was written, not which level it is in.
    // MEASURED in one 50M run -- consecutive tier-0 merge outputs grew monotonically
    // 3.91M -> 9.37M keys, 2.4x -- and the consequence was an inverted tree: the DEEPEST
    // level held a 10.5M run minted early from two ~5M inputs while the second-deepest
    // held a 41.5M run minted late, so the deepest carried 12% of entries instead of the
    // ~61% the capacity model predicts. Fixed runs make the geometry stationary, which is
    // what the graded-K_t capacity model assumes.
    bool fixed_run_size = false;
    // Compaction worker poll interval when idle (ms).
    size_t compaction_poll_ms = 50;
    // IDLE FOLD (2026-09-05). Demand-driven merging leaves a tier resting at
    // any run count up to K until an upstream arrival forces it; a read-heavy
    // phase after a load therefore runs at whatever shape the load stopped in
    // (measured at 1B: 24 live runs vs 10-15 for an adjacent load, 2.4x in
    // Workload E throughput). With no queued/in-flight write maintenance or
    // ready L0 generation, complete disk cohorts can coalesce when
    // foreground scan bytes dominate point-read bytes and CPU/I/O headroom
    // remains. All legal tiers compete by relief/full read+write cost. A recent
    // flush/merge publication is not itself outstanding write pressure.
    // The fold_idle_ms delay now applies ONLY to early closing an active L0
    // generation (which creates a short flush), not to existing disk cohorts.
    // Point-only traffic earns no optional work. Quiet time alone is not a
    // benefit signal. Required capacity progress is independent of this policy.
    // 0 = off (default).
    size_t fold_idle_ms = 0;
    // Optional compaction operating point. Legacy preserves the original
    // concurrency-only policy; paced bounds mixed-read issued bytes and
    // reserves required range progress. No format change; safe across reopen.
    // AXIOM_OPTIONAL_COMPACTION_MODE=legacy|paced overrides this field at open.
    OptionalCompactionMode optional_compaction_mode = OptionalCompactionMode::kLegacy;
    // Actual merge inputs, including an absorbed destination resident. One
    // source plus one resident reduces fan-in; a single-source promotion does not.
    size_t fold_min_runs = 2;
    // Idle L0 close: with the fold active and the write path quiet, an OPEN L0
    // generation holding >= fold_l0_min_runs logical slots is completed by
    // sealing the (non-empty) active set with a flush that spans the remaining
    // slots; the ordinary L0 merge then promotes the generation. Bounds the
    // shape a read phase runs at (measured 2026-09-06: 8-10 runs for 12 of 14
    // minutes because 4-7 L0 flush runs could not merge until the 8th arrived).
    // The minimum keeps a trickle of inserts from producing a tiny run every
    // idle interval.
    size_t fold_l0_min_runs = 4;
    // Periodic malloc_trim(0) interval in ms; 0 disables. The 1-second default
    // keeps flush/compaction transient arenas from masquerading as live DB
    // memory while remaining coarse enough to avoid allocator hot-path work.
    //
    // MEASURED: ~93% of our reported RSS is glibc allocator slack, not data.
    // At 50M keys, post-drain whole-DB delta was 5.21 GB, of which in_use was
    // only 1.91 GB and free_bins 5.34 GB; a single malloc_trim(0) dropped the
    // delta to 0.358 GB. Routing footprint was IDENTICAL (10.03 vs 9.95 b/k)
    // across configurations whose RSS differed 2.6x, so the variation is
    // allocator behavior, not structure.
    //
    // Mechanism: the flush/compaction paths allocate and free multi-MB
    // transients. glibc's M_MMAP_THRESHOLD is dynamic — freeing large mmap'd
    // blocks RAISES it, which pushes subsequent large allocations into the sbrk
    // arena, and arena memory is only returnable from the top. The heap then
    // fragments and stays resident (measured: arena+sbrk 7.25 GB vs mmap
    // 1.22 GB). Trimming on a timer returns it; the interval must stay coarse
    // (seconds) because trim walks the arenas and the freed pages must be
    // re-faulted on next use.
    size_t malloc_trim_interval_ms = 1000;
    // Route Get through TRLMap candidate buckets (tiered mode, fresh database
    // only — a restarted tiered DB has a cold in-memory TRLMap until multi-level
    // replay exists, and falls back to the recency scan).
    bool trlmap_routed_reads = true;
    // TRLMap widen worker: <= 0 disables; <= 1.0 = fill-ratio threshold (avg entries per chunk
    // vs ratio * slots-per-chunk); > 1.0 = bits-per-slot cap. See TRLMap::StartLevelLoadWorkers.
    double trlmap_widen_fill_ratio = 0.0;
    // TRLMap narrow worker: fill fraction (avg entries/slot) below which a level
    // halves its bitspace (demoting the freed slot bit into lookahead). Must sit
    // strictly below trlmap_widen_fill_ratio so the two form a hysteresis band a
    // level cannot oscillate within. <= 0 disables narrowing.
    double trlmap_narrow_fill_ratio = 0.0;
    // K-governor target negative-query FPR (docs/trlmap_k_governor.md). When
    // > 0, the level worker ignores the widen/narrow thresholds: K is derived
    // from distinct key-hash cardinality (duplicate physical versions remain
    // correlated for query-FPR purposes), and each level's bsp/la split is
    // solved from its population for exact resident bytes. There is no fill
    // target to configure; the fills it implies follow from the Chunk cost
    // (TRLMap::kMemoryOptimalFill). 0 = legacy threshold mode.
    double trlmap_governor_fpr = 0.0;
    // Retired: the governor has no fill target any more (see above). Kept only
    // so frozen benchmark adapters that still assign it compile; it is ignored.
    double trlmap_governor_fill_target = 0.0;
    size_t trlmap_widen_poll_ms = 100;
    // Log every flush and every tier merge (start + commit) to stderr. For tests/debugging.
    bool verbose_tiering = false;
    // (Eager supersede-time TRL reclamation removed by design, 2026-07-22:
    // stale routes in deeper runs are reclaimed by those runs' own merges —
    // standard LSM duplicate cleanup. Entries/key is bounded by space
    // amplification, which the K governor absorbs; entries==disk-KVs becomes
    // exact by construction.)
};

// Main database class managing memtables, flushing, and data storage
class Database {
public:
    // Initialize database with configuration
    explicit Database(const DatabaseConfig& config = DatabaseConfig());
    
    // Destructor: ensures all flushes complete
    ~Database();
    storage::PoolStats GetStorageStats() const { return storage_mount_->stats(); }
    struct ObsoleteFileStats {
        uint64_t sstables, bytes, reclaimed_sstables, reclamation_errors;
    };
    ObsoleteFileStats GetObsoleteFileStats() const {
        return {physical_file_stats_->obsolete_sstables.load(std::memory_order_relaxed),
                physical_file_stats_->obsolete_bytes.load(std::memory_order_relaxed),
                physical_file_stats_->reclaimed_sstables.load(std::memory_order_relaxed),
                physical_file_stats_->reclamation_errors.load(std::memory_order_relaxed)};
    }
    
    // Put a key-value pair into the database
    // Returns error code on failure
    std::error_code Put(const uint8_t* key, size_t key_len,
                       const uint8_t* value, size_t value_len);
    std::error_code Delete(const uint8_t* key, size_t key_len);
    Status Put(const WriteOptions& options, Slice key, Slice value);
    Status Merge(const WriteOptions& options, Slice key, Slice operand);
    Status Delete(const WriteOptions& options, Slice key);
    // Delete [begin, end). A later Put remains visible. Range writes currently
    // require WAL-off mode, like other atomic batches.
    Status DeleteRange(Slice begin, Slice end);
    Status DeleteRange(const WriteOptions& options, Slice begin, Slice end);
    // Atomically publish a prepared Put/Delete/DeleteRange batch. WAL batch
    // framing and nondefault column families are not enabled yet.
    Status Write(const WriteBatch& batch);
    Status Write(const WriteOptions& options, const WriteBatch& batch);
    // A recoverable background refusal stops new writes. Existing accepted
    // work retains its owners and retry cadence until its ordered completion.
    Status CheckWriteAdmission() const;
    Status Resume();
    // Lock-free observations; concurrent progress may change them immediately.
    // Supported properties are documented in docs/production/write-stalls.md.
    bool GetIntProperty(Slice name, uint64_t* value) const;
    
    // Get a value by key
    // Returns true if found, false otherwise
    // Sets error code on failure
    bool Get(const uint8_t* key, size_t key_len,
             std::vector<uint8_t>& value_out,
             std::error_code& error);

    // The value and sequence come from the same lookup. NotFound returns the
    // winning retained point/range deletion sequence, or kNoRecordSequence if
    // no record/marker was observed. Errors also return kNoRecordSequence.
    // Legacy SST records have the source run's synthetic maximum sequence.
    static constexpr uint64_t kNoRecordSequence = UINT64_MAX;
    bool GetWithSeq(const uint8_t* key, size_t key_len,
                    std::vector<uint8_t>& value_out, uint64_t& sequence_out,
                    std::error_code& error);

    Snapshot GetSnapshot();
    void ReleaseSnapshot(Snapshot& snapshot) const { snapshot = {}; }
    Status Get(const ReadOptions& options, Slice key, std::vector<uint8_t>* value);
    Status GetWithSeq(const ReadOptions& options, Slice key,
                      std::vector<uint8_t>* value, uint64_t* sequence);
    // Validation observes record identity without evaluating user callbacks.
    Status GetLatestSequence(Slice key, uint64_t* sequence);
    // A retained snapshot keeps conflict history alive. Runs whose sequence
    // upper bound predates it cannot contain a conflicting mutation.
    Status HasWriteSince(Slice key, const Snapshot& snapshot, bool* changed);
    // Validate an actual transaction's key set with one pinned memory view.
    // PRECONDITION: the caller excludes mutations of every supplied key from
    // before this call through its publication (DB's exact-key/range locks).
    // No values are read on the memory path. Recent disk publications use the
    // ordinary routed path. Use HasWriteSince when key ownership is not held.
    Status HasWritesSinceLocked(const Slice* keys, size_t count,
                                const Snapshot& snapshot, bool* changed);

    // ─── RANGE SCAN (docs/range_scan_plan_2026-09-03.md) ───
    // Returns at most `limit` records with key >= start_key in ascending key
    // order, one version per key, newest by the same rule Get uses: memtable
    // records by sequence number, disk runs by recency, memtables over runs.
    // Visibility matches Get: active set, rotated and flushing sets, and every
    // published run. start_len == 0 scans from the first key. Returns false
    // with `error` set only on an I/O failure against a leased run.
    struct ScanRecord {
        std::vector<uint8_t> key;
        std::vector<uint8_t> value;
    };
    // Allocation-free result form: records are appended into one reusable byte
    // buffer and addressed by offsets. A caller that keeps one ScanBuffer per
    // thread pays no heap traffic per scan once its capacity has warmed up.
    // MEASURED reason (10M Workload E, 96 threads, MALLOC_ARENA_MAX=2): per-
    // record allocations put 96 threads on two glibc arenas, 30.5M voluntary
    // context switches and 861 s of kernel time in a 34 s run; the same binary
    // with 16 arenas ran 4.5x faster. Not allocating is the fix that does not
    // depend on an environment variable.
    struct ScanBuffer {
        struct Entry {
            uint32_t key_offset = 0;
            uint32_t key_len = 0;
            uint32_t value_offset = 0;
            uint32_t value_len = 0;
        };
        std::vector<uint8_t> bytes;
        std::vector<Entry> entries;
        void Clear() { bytes.clear(); entries.clear(); }
        const uint8_t* Key(size_t i) const { return bytes.data() + entries[i].key_offset; }
        const uint8_t* Value(size_t i) const { return bytes.data() + entries[i].value_offset; }
    };
    bool Scan(const uint8_t* start_key, size_t start_len, size_t limit,
              ScanBuffer& out, std::error_code& error);
    // Convenience form for tests and callers that want owned records.
    bool Scan(const uint8_t* start_key, size_t start_len, size_t limit,
              std::vector<ScanRecord>& out, std::error_code& error);
    Status Scan(const ReadOptions& options, Slice start, size_t limit, ScanBuffer* out);
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options = {});
    // One snapshot for the entire call. Output arrays have count elements;
    // per-key failures are reported in statuses, preserving input order.
    Status MultiGet(const ReadOptions& options, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses);
    // Internal bounded source for family/transaction wrappers. Prepare is CPU
    // only: it may run with the preceding window's reads in flight, so it must
    // neither use the caller's I/O ring nor release the DB lifetime lock.
    // Its key bytes remain owned until Finish, which runs after the window has
    // drained and can safely resolve private merges or unwrap TTL values.
    struct MultiGetSource {
        void* context;
        void (*prepare)(void*, size_t begin, size_t count, Slice* keys);
        void (*finish)(void*, size_t begin, size_t count) = nullptr;
    };
    Status MultiGet(const ReadOptions& options, size_t count,
                    std::vector<uint8_t>* values, Status* statuses,
                    const MultiGetSource& source);
    // Relaxed counters for the scan path, decomposed so a benchmark can report
    // pages and bytes per scan, memtable work per scan, and where items came
    // from. Read once at the end of a phase and differenced.
    struct ScanStats {
        uint64_t scans = 0;
        uint64_t items = 0;
        uint64_t memtable_items = 0;
        uint64_t disk_items = 0;
        uint64_t runs_consulted = 0;
        uint64_t runs_deferred = 0;  // sources covered by a leased durable output
        uint64_t runs_resumed = 0;   // deferred sources activated at a boundary
        uint64_t pages_read = 0;
        uint64_t pages_decoded = 0;   // pages the merge actually consumed; read - decoded = wasted
        uint64_t page_bytes = 0;
        uint64_t memtable_cursors = 0;
        uint64_t memtable_tail_records = 0;
        uint64_t memtable_tail_candidates = 0; // visible in-range entries considered for tail heaps
        uint64_t memtable_index_builds = 0;
        uint64_t waves = 0;   // batched I/O submissions (first wave + refills)
        uint64_t errors = 0;
        uint64_t cache_pages = 0;   // scan pages served from the page cache
        // Retired scan-merge admission: scans are never delayed for merges.
        // The fields remain zero so existing scan-sample writers stay valid.
        uint64_t admission_rate = 0;
        uint64_t admission_requests = 0;
        uint64_t admission_wait_ns = 0;
        uint64_t admission_up = 0;
        uint64_t admission_down = 0;
        uint64_t device_ops = 0; // physical waves, excluding fully cached waves
        uint64_t device_ns = 0;  // summed service after admission, not elapsed phase time
    };
    ScanStats GetScanStats() const;
    // Complete runs per tier, index 0 = L0 (physical runs), last = bottom.
    std::vector<size_t> RunsPerTier() const;
    // Bytes of record pages between [begin, end) in every published run:
    // data pages from each run's candidate page for begin up to end's
    // candidate page, excluding unused gaps between a run's files. Includes
    // older versions not yet merged; a range inside one page counts nothing;
    // memtables are not counted. In-memory page indexes and chunk lists only:
    // no I/O, no allocation proportional to the database.
    uint64_t ApproximateDiskBytes(const std::vector<uint8_t>& begin,
                                  const std::vector<uint8_t>& end) const;
    // Up to parts-1 keys strictly inside (begin, end) that split it into
    // parts of similar on-disk size: inter-chunk separators of all runs,
    // chosen by ApproximateDiskBytes. In-memory metadata only.
    std::vector<std::vector<uint8_t>> RangeSplitPoints(const std::vector<uint8_t>& begin,
                                                       const std::vector<uint8_t>& end, size_t parts) const;
    // Number of idle-fold merges claimed (DatabaseConfig::fold_idle_ms).
    uint64_t IdleFolds() const { return stat_idle_folds_.load(std::memory_order_relaxed); }
    uint64_t IdleL0Closes() const { return stat_l0_closes_.load(std::memory_order_relaxed); }
    // Page cache counters; zero-valued with budget 0 when the cache is off.
    PageCache::Stats GetPageCacheStats() const;

    // MISS AUTOPSY: re-walk the disk-probe chain for one key with per-stage
    // tracing (candidates, metadata shape, fence result, file mapping, raw
    // pread). Diagnostic only; returns a single-line report.
    std::string DebugProbeKey(const uint8_t* key, size_t key_len);
    // Full first-failure autopsy: immediate key probe, current LSM/TRL
    // topology, and the bounded structural-event history that led here.
    std::string DebugFailureSnapshot(const uint8_t* key, size_t key_len);

    // Get configuration
    const DatabaseConfig& GetConfig() const { return config_; }
    
    // Get number of active memtables
    size_t GetActiveMemtableCount() const;
    
    // Get number of MemtableSets in flush queue
    size_t GetFlushQueueSize() const;
    uint64_t GetFusedL0PromotionCount() const {
        return fused_l0_promotions_.load(std::memory_order_relaxed);
    }
    uint64_t GetUpperCohortFusionCount() const {
        return upper_cohort_fusions_.load(std::memory_order_relaxed);
    }
    uint64_t GetExactCohortCarryCount() const {
        return exact_cohort_carries_.load(std::memory_order_relaxed);
    }
    uint64_t GetExactCarryLookaheadDecisionCount() const {
        return exact_carry_lookahead_decisions_.load(std::memory_order_relaxed);
    }
    uint32_t GetExactCarryLargestCommittedSourceTier() const {
        return exact_carry_largest_committed_source_tier_.load(std::memory_order_relaxed);
    }
    uint64_t GetCoalescedL0FlushCount() const {
        return coalesced_l0_flushes_.load(std::memory_order_relaxed);
    }
    uint64_t GetCoalescedL0InputSetCount() const {
        return coalesced_l0_input_sets_.load(std::memory_order_relaxed);
    }
    uint64_t GetCoalescedL0MaxBatch() const {
        return coalesced_l0_max_batch_.load(std::memory_order_relaxed);
    }
    struct L0GenerationStats {
        uint32_t configured_generations = 0;
        uint32_t full_speed_generations = 0;
        uint32_t runs_per_generation = 0;
        size_t current_logical_runs = 0;
        size_t peak_logical_runs = 0;
        uint64_t current_admission_divisor_milli = 1000;
        uint64_t peak_admission_divisor_milli = 1000;
    };
    L0GenerationStats GetL0GenerationStats() const {
        const size_t current = bucket_id_allocator_
            ? bucket_id_allocator_->GetLogicalRunCountInTier(0) : 0;
        return {config_.l0_max_generations,
                config_.l0_full_speed_generations,
                config_.k_l0,
                current,
                peak_l0_logical_runs_.load(std::memory_order_relaxed),
                L0AdmissionDivisorMilli(
                    current, config_.k_l0,
                    config_.l0_full_speed_generations),
                peak_l0_admission_divisor_milli_.load(
                    std::memory_order_relaxed)};
    }
    struct CompactionConcurrencyStats {
        uint64_t active;
        uint64_t peak;
        uint64_t executor_threads;
        uint64_t active_range_workers;
        uint64_t peak_range_workers;
        uint64_t range_batches;
        uint64_t range_tasks;
        uint64_t visibility_transitions;
        uint64_t visibility_wait_ns;
        uint64_t visibility_hold_ns;
        uint64_t retired_reader_wait_ns;
    };
    CompactionConcurrencyStats GetCompactionConcurrencyStats() const;
    struct RouteTransientMemoryStats {
        uint64_t sequence = 0;
        uint64_t scratch_reserved_live_bytes = 0;
        uint64_t scratch_reserved_peak_bytes = 0;
        uint64_t map_debt_reserved_live_bytes = 0;
        uint64_t map_debt_reserved_peak_bytes = 0;
        uint64_t map_transient_reserved_live_bytes = 0;
        uint64_t map_transient_reserved_peak_bytes = 0;
        uint64_t gate_reserved_live_bytes = 0;
        uint64_t gate_reserved_peak_bytes = 0;
    };
    RouteTransientMemoryStats GetRouteTransientMemoryStats() const;
    
    // Force flush of all memtables to SSTables (blocks until complete)
    // Useful for testing and ensuring data is persisted to disk
    void ForceFlush();
    Status CompactRange(std::optional<Slice> begin = {}, std::optional<Slice> end = {});
    
    // Once foreground clients have stopped, prevent new optional compactions
    // before collecting close-time diagnostics or waiting on other owners.
    // Idempotent; performs no flush/drain and does not stop workers. The caller
    // must still call Shutdown (also invoked by the destructor).
    void BeginShutdown();
    // Graceful durability boundary: close admission, flush and drain, then join.
    void Shutdown();

    // True only when terminal shutdown canceled an exact route transfer after
    // rolling its registered output back to intact source runs.  The durable
    // database is valid, but this process's partially transferred in-memory
    // route map must not be sampled as though it described that durable state.
    bool RoutingStateRequiresReopen() const {
        return routing_state_requires_reopen_.load(std::memory_order_acquire);
    }
    
    // Print bucket metadata summary statistics
    void PrintBucketStats() const;

    struct MemtablePipelineStats {
        size_t immutable_sets = 0;
        size_t peak_immutable_sets = 0;
        size_t queued_sets = 0;
        size_t set_capacity_bytes = 0;
        size_t pipeline_budget_bytes = 0;
        size_t resident_pipeline_budget_bytes = 0;
        size_t minimum_set_reservation_bytes = 0;
        size_t current_reserved_bytes = 0;
        size_t peak_reserved_bytes = 0;
        size_t live_reservations = 0;
        size_t peak_live_reservations = 0;
        size_t last_set_reservation_bytes = 0;
        size_t minimum_grant_bytes = 0;
        size_t maximum_grant_bytes = 0;
        uint64_t grant_count = 0;
        uint64_t shrunk_grant_count = 0;
        uint64_t reservation_wait_count = 0;
        uint64_t reservation_wait_ns = 0;
        size_t compaction_workspace_reserved_bytes = 0;
        size_t compaction_workspace_peak_reserved_bytes = 0;
        size_t compaction_workspace_live_reservations = 0;
        size_t compaction_workspace_peak_live_reservations = 0;
        size_t compaction_workspace_pending_bytes = 0;
        uint64_t compaction_workspace_grant_count = 0;
        uint64_t compaction_workspace_wait_count = 0;
        uint64_t compaction_workspace_wait_ns = 0;
        uint64_t compaction_workspace_cancel_count = 0;
        size_t cache_reserved_bytes = 0;
        size_t cache_peak_reserved_bytes = 0;
        uint64_t cache_reclaims = 0;
        uint64_t cache_reclaim_ns = 0;
    };
    MemtablePipelineStats GetMemtablePipelineStats() const {
        MemtableBudgetController::Snapshot budget;
        if (memtable_budget_) budget = memtable_budget_->GetSnapshot();
        return {immutable_memtable_sets_.load(std::memory_order_relaxed),
                peak_immutable_memtable_sets_.load(std::memory_order_relaxed),
                flush_queue_len_.load(std::memory_order_relaxed),
                config_.num_memtables * config_.max_memtable_size,
                budget.memtable_limit_bytes,
                budget.total_bytes,
                budget.minimum_set_bytes,
                budget.reserved_bytes,
                budget.peak_reserved_bytes,
                budget.live_reservations,
                budget.peak_live_reservations,
                budget.last_grant_bytes,
                budget.minimum_grant_bytes,
                budget.maximum_grant_bytes,
                budget.grant_count,
                budget.shrunk_grant_count,
                budget.wait_count,
                budget.wait_ns,
                budget.workspace_reserved_bytes,
                budget.workspace_peak_reserved_bytes,
                budget.workspace_live_reservations,
                budget.workspace_peak_live_reservations,
                budget.pending_workspace_bytes,
                budget.workspace_grant_count,
                budget.workspace_wait_count,
                budget.workspace_wait_ns,
                budget.workspace_cancel_count,
                budget.cache_reserved_bytes,
                budget.cache_peak_reserved_bytes,
                budget.cache_reclaims,
                budget.cache_reclaim_ns};
    }
    struct MemtableShardStats {
        size_t initial_shards = 0;
        size_t maximum_shards = 0;
        size_t current_shards = 0;
        size_t peak_shards = 0;
        uint64_t generations = 0;
        uint64_t grows = 0;
        uint64_t shrinks = 0;
    };
    MemtableShardStats GetMemtableShardStats() const {
        return {config_.num_memtables,
                memtable_shard_limit_,
                current_memtable_shards_.load(std::memory_order_relaxed),
                peak_memtable_shards_.load(std::memory_order_relaxed),
                memtable_shard_generations_.load(std::memory_order_relaxed),
                memtable_shard_grows_.load(std::memory_order_relaxed),
                memtable_shard_shrinks_.load(std::memory_order_relaxed)};
    }
    struct MemtableMemoryStats {
        Memtable::MemoryUsage active;
        Memtable::MemoryUsage immutable;
        Memtable::MemoryUsage prepared;
        MemtablePool::MemoryStats pooled;
        size_t active_sets = 0;
        size_t immutable_sets = 0;
        size_t prepared_sets = 0;
        size_t recycled_slab_bytes = 0;
    };
    MemtableMemoryStats GetMemtableMemoryStats() const;
    
    // Get TRLMap pointer for tests (key-to-bucket mapping). May be null.
    TRLMap* GetTRLMap() { return trl_map_.get(); }
    const TRLMap* GetTRLMap() const { return trl_map_.get(); }

    // Get bucket ID allocator (for compaction: allocate/reuse output id, register compacted run).
    BucketIdAllocator* GetBucketIdAllocator() { return bucket_id_allocator_.get(); }
    const BucketIdAllocator* GetBucketIdAllocator() const { return bucket_id_allocator_.get(); }
    
    // In-memory fence/metadata footprint, aggregated across live buckets.
    struct FenceMemory {
        uint64_t compressed_chunk_seps = 0;  // all encoded intra-chunk separator blobs
        uint64_t restart_chunk_seps = 0;
        uint64_t legacy_chunk_seps = 0;
        uint64_t restart_chunks = 0;
        uint64_t legacy_chunks = 0;
        uint64_t inter_chunk_seps = 0;       // raw inter-chunk separators
        uint64_t fence_pointers_raw = 0;
        uint64_t valid_bitmaps = 0;
        uint64_t sstable_ids = 0;
        uint64_t chunk_structs = 0;          // ChunkEntry bookkeeping
        uint64_t total = 0;
        size_t buckets = 0;
    };
    FenceMemory GetFenceMemory() const {
        FenceMemory fm;
        uint64_t encoded_chunks = 0;
        // Published metadata is immutable and owned by reference count, so
        // only the run list is copied under the lock. Walking every chunk of
        // every run there held the lock for time proportional to the whole
        // database, and a retirement waiting for it exclusively blocks reads.
        std::vector<std::shared_ptr<const BucketMetadata>> runs;
        {
            std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
            runs.reserve(bucket_metadata_.size());
            for (const auto& [id, md] : bucket_metadata_) runs.push_back(md);
        }
        for (const auto& md : runs) {
            fm.buckets++;
            fm.fence_pointers_raw += md->fence_pointers_raw.size();
            fm.valid_bitmaps += md->valid_pages_bitmap.size();
            fm.sstable_ids += md->sstable_ids.size() * sizeof(uint64_t);
            for (const auto& c : md->chunks) {
                fm.compressed_chunk_seps += c.compressed_data.size();
                ++encoded_chunks;
                fm.chunk_structs += sizeof(c);
            }
            for (const auto& sep : md->chunk_separators) fm.inter_chunk_seps += sep.size();
        }
        if (RestartFenceEnabled()) {
            fm.restart_chunk_seps = fm.compressed_chunk_seps;
            fm.restart_chunks = encoded_chunks;
        } else {
            fm.legacy_chunk_seps = fm.compressed_chunk_seps;
            fm.legacy_chunks = encoded_chunks;
        }
        fm.total = fm.compressed_chunk_seps + fm.inter_chunk_seps + fm.fence_pointers_raw +
                   fm.valid_bitmaps + fm.sstable_ids + fm.chunk_structs;
        return fm;
    }

    // Read-path counters (relaxed atomics, negligible cost): decompose Gets
    // into bucket probes, wasted probes (scan found nothing — false-positive
    // candidates or stale ordering), and page reads. The historical aggregate
    // includes scan pages (including cached scan prefixes); policy accounting
    // keeps those separate from physical point-read pages.
    struct ReadStats {
        uint64_t gets;
        uint64_t bucket_probes;
        uint64_t probe_misses;
        uint64_t page_reads;
        uint64_t fallback_passes;  // second probe attempts (skip/unresolved triggers)
        uint64_t probe_fp;         // wasted: fingerprint false positive (run lacks key)
        uint64_t probe_stale;      // wasted: route outlived its run (read failed)
        uint64_t probe_reprobe;    // wasted: re-probe from the retry ladder
        uint64_t zero_cand_reappear; // false misses: no candidates, then candidates
        // probe_fp split by the TIER whose run burned the probe. Compared
        // against the per-level fcN prediction (TRLMap DrainDiagString): match
        // confirms the filter model level by level; a per-tier excess names a
        // second source (e.g. a merge's insert-before-remove duplicate window)
        // and the tier it lives on.
        std::array<uint64_t, 16> probe_fp_tier;
        uint64_t device_ops = 0; // point requests, excluding page-cache hits
        uint64_t device_ns = 0;  // summed service after admission
    };
    ReadStats GetReadStats() const {
        ReadStats rs{stat_gets_.load(std::memory_order_relaxed),
                     stat_bucket_probes_.load(std::memory_order_relaxed),
                     stat_probe_misses_.load(std::memory_order_relaxed),
                     stat_get_page_reads_.load(std::memory_order_relaxed) +
                         stat_scan_page_reads_.load(std::memory_order_relaxed),
                     stat_fallback_passes_.load(std::memory_order_relaxed),
                     stat_probe_fp_.load(std::memory_order_relaxed),
                     stat_probe_stale_.load(std::memory_order_relaxed),
                     stat_probe_reprobe_.load(std::memory_order_relaxed),
                     stat_zero_cand_reappear_.load(std::memory_order_relaxed),
                     {}};
        for (size_t t = 0; t < rs.probe_fp_tier.size(); ++t)
            rs.probe_fp_tier[t] = stat_probe_fp_tier_[t].load(std::memory_order_relaxed);
        rs.device_ops = stat_get_device_ops_.load(std::memory_order_relaxed);
        rs.device_ns = stat_get_device_ns_.load(std::memory_order_relaxed);
        return rs;
    }

    // Get bucket IDs sorted by recency (newest first)
    // Returns vector of bucket_id strings, ordered from most recent to oldest
    std::vector<std::string> GetBucketsByRecency() const;

    // Debug: candidate page for a key per the LIVE in-memory metadata of a bucket
    // (what Get actually consults). SIZE_MAX if bucket unknown / no candidate.
    size_t DebugCandidatePage(const std::string& bucket_id, const std::vector<uint8_t>& key) const {
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        if (!bucket_id_allocator_) return SIZE_MAX;
        auto it = bucket_metadata_.find(
            static_cast<uint16_t>(bucket_id_allocator_->ParseBucketId(bucket_id)));
        if (it == bucket_metadata_.end()) return SIZE_MAX;
        return it->second->find_candidate_page(key);
    }

    // True when no tier currently qualifies for a merge and no merge is in flight.
    // (Tiered mode; always true when num_tiers == 1.)
    bool CompactionQuiescent() const;
    // Preferred L0 set size. Legacy payload sizing grows linearly with on-disk
    // bytes (bounded by max_adaptive_memtable_size); fixed mode returns the
    // configured base. Under memtable_pipeline_budget_bytes this remains a
    // stable preferred batch size while NewMemtableSet dynamically grants a
    // physical cap from currently unreserved pipeline bytes.
    size_t AdaptiveSetBytes() const;

    // ─── Write admission control ────────────────────────────────────────────────
    // ONE gate, not one per downstream stage. The write pipeline moves at the speed of
    // its slowest stage, so admitting writes against the fastest one is precisely what
    // manufactures deferred debt: bounding only the flush queue let writers outrun
    // compaction to 17 runs against a trigger of 4, and that debt reappeared later as a
    // multi-minute drain rather than as backpressure at the time it was incurred.
    //
    // WritePressurePct normalises every stage onto one scale so they can be compared:
    //   100 == that stage requests slowdown, 200 == its hard stop.
    // The L0 term additionally publishes a continuous inverse-rate divisor;
    // the common token bucket applies it when L0 wins or any worse stage is
    // already applying pressure.
    // True when `tier` is full AND something upstream needs room in it -- the
    // demand-driven merge condition. Shared by the scheduler and CompactionQuiescent so
    // "work remains" cannot mean two different things in the two places.
    bool TierWantsMerge(uint32_t tier, uint64_t upstream_runs_ahead = 0) const;
    // No outstanding write maintenance AND serviceable foreground byte demand.
    // Close disables admission under compacting_mutex_; both disk-fold and
    // voluntary L0-close claims recheck this predicate under that same lock.
    // All legal topology choices are compared together before any claim.
    bool IdleFoldEligible() const;
    void ObserveScanFoldPolicy(uint64_t now_ns) const;
    void ChangeScanCompactionRuns(int64_t change) const;
    void PublishScanCompactionPressureLocked() const;
    bool UpstreamNeedsRoom(uint32_t tier) const;
    bool CanGrowYoungPreterminal(uint32_t feeder_tier) const;
    // Scan-funded growth is legal at every disk edge, including complete L0
    // generations. Required penultimate progress retains its existing owner.
    bool CanGrowYoungResident(uint32_t feeder_tier, bool scan_driven,
                              bool grouped = false) const;
    bool RollingPreterminalNeedsMass() const;
    // True when no run in the feeder, preterminal or bottom tier is between
    // MarkRunsRetiring and RemoveRun. The bottom hold is decided only then.
    bool RollingTiersSettled(uint32_t feeder_tier) const;
    // Completes an open L0 generation while idle (see fold_l0_min_runs).
    // Returns true when a set was sealed for that purpose.
    struct IdleL0ClosePlan {
        uint64_t generation = 0;
        uint32_t next_slot = 0;
        uint32_t filled = 0;
        ScanFoldPolicy::Target target;
        uint64_t geometry_epoch = 0;
        uint64_t resident_pages = 0; // already priced optional L0 growth, or 0
    };
    // Caller holds active_set_mutex_ (shared for planning, exclusive for claim).
    bool PlanIdleL0CloseLocked(IdleL0ClosePlan* plan) const;
    bool TryCloseL0GenerationIdle(const IdleL0ClosePlan& planned);
    std::vector<ScanFoldPlan> SnapshotScanFoldTopology(size_t num_tiers) const;
    void NoteWriteActivity();
    std::atomic<uint64_t> stat_l0_closes_{0};
    std::atomic<uint64_t> last_write_activity_ns_{0};
    std::atomic<uint64_t> stat_idle_folds_{0};
    mutable std::mutex scan_fold_mutex_;
    mutable ScanFoldPolicy scan_fold_policy_;
    mutable uint64_t scan_fold_sample_ns_ = 0; // Guarded by scan_fold_mutex_.
    mutable uint64_t scan_compaction_removed_runs_ = 0; // Same mutex.
    mutable ScanCompactionPressure scan_compaction_pressure_;
    // Fixed per-database, cache-line-separated foreground counters. Reuse
    // the existing writer ordinal; no new TLS registration, global hot line,
    // per-record state, or per-Put clock. Collisions remain atomic above128
    // concurrent writers, with no client-count cap.
    struct alignas(64) ForegroundWriteCounter {
        std::atomic<uint64_t> operations{0}, bytes{0};
    };
    std::array<ForegroundWriteCounter, 128> foreground_write_counters_{};
    // generation+1; an early L0 close selects its flush/promotion. Do not let
    // downstream fusion expand it beyond the selected topology target.
    std::atomic<uint64_t> scan_optional_l0_generation_{0};
    // A bound for this pending, already admitted job, not accumulated credit.
    std::atomic<uint64_t> scan_optional_l0_resident_pages_{0};
    // True when the oldest L0 generation has every slot represented by either
    // a complete disk run or a sealed set still in the flush queue.  This is
    // the single demand predicate for fused L0: both L0 scheduling and the
    // downstream tier's "upstream needs room" decision must count the same
    // logical generation, or a full tier 1 can deadlock a 6-disk + 2-memory
    // generation that cannot publish into it.
    bool FusedL0GenerationReady() const;
    // True when every logical slot of the oldest L0 generation is durably
    // represented. A coalesced physical run may cover several slots.
    bool L0GenerationReadyOnDisk() const;
    // K_t for `tier`: the graded run count, which is simultaneously that tier's
    // bucket-id range, its merge trigger, its hard run cap, and (as
    // ceil(log2 K_t)) its TRLMap level's value width. One number, four roles --
    // every caller must use this rather than reading k_l0/k_general directly, or
    // those roles drift apart.
    // Compaction run fanout. This is deliberately not called K: K is the
    // TRLMap-wide hash output width (bsp + lookahead), whereas this quantity
    // controls how many physical runs a tier accumulates before merging.
    uint32_t RunsPerMergeForTier(uint32_t tier) const;
    // Fanout by distance from the last graded tier: rolling-bottom and legacy
    // geometric-v1 share this empty-source regrading rule. Singleton callers
    // exclude the terminal tier; geometric-front-v2 never regrades a tier.
    uint32_t RunsPerMergeForTierOf(uint32_t tier, size_t num_tiers) const;
    // Hard run limit for `tier`, derived from its bucket-id range minus the ids that
    // in-flight allocations may hold. Structural, not a policy knob.
    // Ids this tier can currently NAME (its TRLMap level's value span). The physical
    // bound, taken from the structure that must encode it -- never from K_t, which is
    // policy and moves first.
    uint32_t TierAddressableWindow(uint32_t tier) const;
    uint32_t TierHardCap(uint32_t tier) const;
    // MERGE PACING (range dispatch). Foreground ingest bytes that can still
    // arrive before a merge claiming `source_tier` delays the next merge that
    // would naturally start: the next L0 generation (two generations of
    // logical L0 runs, counting the one being merged) and, for deeper
    // sources, the upstream tier reaching its own merge trigger. Zero means
    // the merge is already due and runs every remaining range at once.
    uint64_t MergeSlackBytes(uint32_t source_tier, uint64_t upstream_run_bytes) const;
    // Ingest bytes the L0 generation ring can still absorb (MergeSlackBytes' first term).
    uint64_t L0SlackBytes() const;
    // Upstream runs expected to arrive while this full tier's merge runs, beyond what
    // L0 absorbs: ingest x the merge's measured duration, in upstream-run units.
    uint64_t RequiredMergeRunwayRuns(uint32_t tier);
    // Last required deep merge's achieved work rate (read + write bytes per second).
    std::atomic<uint64_t> required_merge_work_bps_{0};
    // MERGE PACING (relief). Foreground device read bytes/s that a merge
    // claiming `source_tier` frees on completion: the scan startup reads of
    // `removed_runs` plus those of every upstream tier queued behind it (each
    // tier that needs room in the next, from source_tier upward, whose runs
    // collapse to one once the cascade proceeds). Measured by ScanFoldPolicy;
    // zero without scan traffic. Writes the run count used to *runs.
    double MergeReliefBytesPerSecond(uint32_t source_tier, uint32_t removed_runs,
                                     uint32_t* runs = nullptr) const;
    uint64_t ForegroundWriteBytes() const;
    // Foreground consumption shared by every merge's pace (merge_pace.h).
    // Re-measured at most once per CompactionExecutor::kGateRecheckNs from
    // CallerSlack, foreground write bytes and foreground device read bytes;
    // callers within the period reuse the last measurement.
    struct ForegroundLoad {
        double idle_share = 1;          // 1 = no foreground
        double foreground_read_bps = 0;
        double ingest_bps = 0;
    };
    ForegroundLoad SampleForegroundLoad();
    uint32_t L0RoutingLevelForBucket(uint32_t bucket_id) const;
    uint32_t RoutingLevelForTier(uint32_t tier) const;
    struct RollingResidentFold {
        uint16_t resident;
        uint64_t resident_pages;
        uint64_t incoming_pages;
    };
    // Called under compacting_mutex_ after incoming identities are validated.
    // Metadata-only and non-mutating; claims/publication remain with caller.
    std::optional<RollingResidentFold> SelectOversizedRollingResident(
        uint32_t source_tier, const std::vector<uint32_t>& incoming) const;
    // Structural deepening predicate. Evaluated only at a deepest-tier fold
    // boundary and only over settled durable route entries. Three quarters is
    // the geometric ownership target: at least 75% of durable records retain
    // the bottom's zero-bit value field, while an over-dominant bottom is no
    // longer rewritten for each fixed-size incoming cohort.
    bool BottomShouldDeepen() const;
    // Front-v2 predictive boundary. For a bottom fold B <- S with all other
    // routes U, |B union S| >= max(|B|,|S|). If that lower bound already owns
    // three quarters of max(B,S)+U, the post-fold target is guaranteed without
    // an overlap estimate. This permits the empty K=8 front tier to be
    // published before the expensive fold begins.
    bool BottomFoldGuaranteesDeepen() const;
    uint64_t GetGeometricDeepeningCount() const {
        return geometric_deepenings_.load(std::memory_order_relaxed);
    }
    // True when `tier` can accept one more physical run without exceeding TierHardCap.
    // Asked by every run-creating path (flush -> tier 0, merge of t -> tier t+1).
    bool TierHasRoomFor(uint32_t tier) const;
    // Runs in `tier` that no merge has claimed, i.e. work still deferred. Caller must
    // hold compacting_mutex_.
    size_t TierBacklogLocked(uint32_t tier) const;
    // `src`, when non-null, reports WHICH term was the max: kBpSrcQueue or
    // kBpSrcTier. Only the pressured path asks, so the unpressured Put is
    // unchanged.
    enum : uint8_t { kBpSrcQueue = 0, kBpSrcTier = 1 };
    uint32_t FlushPressurePct() const;
    uint32_t WritePressurePct(uint8_t* src = nullptr) const;
    void ApplyWriteBackpressure(size_t write_bytes);
    // Forensics for drain instrumentation: why is CompactionQuiescent false?
    // "inflight=N tiers=[t0:runs/k ...]" — tiers at/over their k are the busy
    // trigger; inflight>0 with all tiers under k means a merge is executing
    // (or a leaked counter).
    std::string CompactionStateString() const;
    // Put-path stall attribution. The interleaving contract is a bound on the
    // WORST put, so each blocking site reports its own max: the site whose max
    // tracks the harness's put max IS the stall. Means are useless here — one
    // 200ms stop wait hides completely in a 1.15us mean.
    // "bp=<max_ms>/<n> set=<max_ms>/<n> rot=<max_ms>/<n>"
    std::string WriteStallDiagString() const;
    // Entry-weighted effective K and the false-candidate rate it implies, weighted by
    // each RUN's size (a TRLMap value IS a bucket id, so value v's entries are run v's
    // KVs). DrainDiagString's fc is computed at the FIELD width and therefore understates
    // whenever entries carry the smaller K they were born with.
    std::string EffectiveKDiagString() const;

private:
    // Resumable scan state (database_scan.cpp): ScanOnce runs one to its
    // first result; a forward iterator continues one across refills.
    class ScanSession;
    friend class DatabaseIterator;
    friend class DB;
    friend class Transaction;
    friend struct ReadableMemoryTestPeer;
    // Only the facade may supply this proof: every conflicting point/range
    // mutation owns exact-key access through the lifetime of this call.
    Status WriteKeyOwned(const WriteOptions& options, const WriteBatch& batch,
                         uint64_t* durable_mark = nullptr);
    Status PrepareExternalFile(const std::string& directory, uint32_t family, uint64_t ttl,
                               std::unique_ptr<struct PreparedExternalRun>* output);
    Status IngestExternalFile(struct PreparedExternalRun& prepared);
    Status CaptureCheckpoint(CheckpointImage* image);
    std::function<void(const char*)> ingest_test_hook_;
    SnapshotMutationGate snapshot_mutations_;
    bool OwnsSnapshot(const Snapshot& snapshot) const;
    struct PublishedReadMetadata;
    void ResolveReadLeases(const PublishedReadMetadata& view, const uint8_t* key, size_t key_len,
        const uint16_t* candidates, size_t candidate_count,
        absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8>& leases,
        bool& had_unresolved) const;
#if AXIOM_MERGE_LOCALIZE_VERIFY
    void ResolveReadCandidates(const uint8_t* key, size_t key_len,
        std::vector<uint16_t>& candidates, absl::InlinedVector<uint16_t, 8>& bucket_order,
        bool& had_unresolved);
    void ResolvePendingOutputsLegacy(const absl::InlinedVector<uint16_t, 4>& unresolved,
        const std::unordered_map<uint16_t, std::vector<uint16_t>>& pending,
        absl::InlinedVector<std::pair<uint64_t, uint16_t>, 8>& by_recency, bool& had_unresolved);
    // Re-reads the key at read_before with the legacy resolution and aborts if the
    // answer differs from the given localized one (found, sequence, type, value).
    void VerifyLocalizedRead(const uint8_t* key, size_t key_len, uint64_t read_before,
        uint64_t minimum_sequence, bool found, uint64_t sequence, RecordType type,
        const std::vector<uint8_t>& value, bool multiget);
#endif
    std::error_code WriteRecord(const uint8_t* key, size_t key_len,
                                const uint8_t* value, size_t value_len,
                                RecordType type);
    template<bool NoSlowdown>
    std::error_code WriteRecordImpl(const uint8_t* key, size_t key_len,
                                    const uint8_t* value, size_t value_len,
                                    RecordType type);
    Status WriteWithOptions(const WriteOptions& options, Slice key, Slice value,
                            RecordType type);
    Status WriteBatchImpl(const WriteOptions& options, const WriteBatch& batch,
                          bool key_owned = false, uint64_t* wal_mark = nullptr);
    Status WritePointBatchImpl(const WriteOptions& options, const WriteBatch& batch,
                              size_t bytes, bool has_merges, bool key_owned, uint64_t* wal_mark);
    using BatchPreparationLock = IoAdmissionLock<std::unique_lock<std::shared_mutex>>;
    using SharedBatchPreparationLock = IoAdmissionLock<std::shared_lock<std::shared_mutex>>;
    using ActiveSetLock = IoAdmissionLock<std::unique_lock<std::shared_mutex>>;
    using SharedActiveSetLock = IoAdmissionLock<std::shared_lock<std::shared_mutex>>;
    BatchPreparationLock LockBatchPreparation(bool no_wait = false,
                                               bool cancellable = false);
    SharedBatchPreparationLock LockSharedBatchPreparation(bool no_wait);
    ActiveSetLock LockActiveSetForWrite(bool no_wait);
    int WriteAdmissionError() const noexcept;
    void ThrowIfWriteAdmissionRejected() const;
    bool GetOnce(const uint8_t* key, size_t key_len, std::vector<uint8_t>& value_out,
                 uint64_t& sequence_out, std::error_code& error, uint64_t read_before,
                 RecordType* type_out = nullptr, uint64_t minimum_sequence = 0);
    bool GetAtReadBefore(const uint8_t* key, size_t key_len, std::vector<uint8_t>& value_out,
                         uint64_t& sequence_out, std::error_code& error, uint64_t read_before,
                         RecordType* type_out = nullptr, uint64_t minimum_sequence = 0);
    struct ReadResolution {
        const Slice* exact_key = nullptr;
        uint64_t sequence = kNoRecordSequence;
        Status status;
        // Iterator lookahead may return a verified prefix before surfacing an
        // error at its next record. Point and bounded Scan callers stay atomic.
        bool preserve_scan_prefix = false;
    };
    Status ResolveMergeRead(uint64_t read_before, Slice key, std::vector<uint8_t>* value,
                             uint64_t* sequence);
    bool ScanOnce(const uint8_t* start_key, size_t start_len, size_t limit,
                  ScanBuffer& out, std::error_code& error, uint64_t read_before = UINT64_MAX,
                  const ReadOptions* options = nullptr, Slice prefix = {},
                  size_t max_bytes = SIZE_MAX, bool reverse = false,
                  bool exclusive_start = false, bool unbounded_start = false,
                  ReadResolution* resolution = nullptr);
    // Logical batches and external-run publication change this epoch. Latest
    // reads retry a crossing publication; fixed snapshots use their sequence
    // boundary and retained versions without depending on later publication.
    WritePublicationEpoch range_write_epoch_;
    std::mutex range_publication_mutex_;
    bool ReclaimRetiredBatchEmpty(bool wait);
    std::atomic<uint64_t> no_slowdown_rejections_{0};
    uint64_t TombstoneGcBefore(const std::vector<std::string>& inputs);
    friend struct FdCacheEpochTestPeer;
    friend struct FlushOwnershipTestPeer;
    friend struct ScanCoverageTestPeer;
    friend struct ScanSessionTestPeer;
    friend struct GetBoundaryTestPeer;
    friend struct DatabaseSequenceReadTestPeer;
    friend struct DatabaseFileLifetimeTestPeer;
    friend struct DatabaseDeleteTestPeer;
    friend struct DatabaseBatchTestPeer;
    friend struct DatabaseSnapshotTestPeer;
    friend struct DatabaseRangeDeleteTestPeer;
    friend struct WriteStallTestPeer;
    friend struct YoungRunFoldTestPeer;
    friend struct RollingResidentFoldTestPeer;
    friend struct RollingSizingTestPeer;
    friend struct GroupedScanFoldTestPeer;
    friend struct ScanFoldPolicyTestPeer;
    friend struct StagingMigrationProgressTestPeer;
    friend struct SharedPipelineCacheTestPeer;
    friend struct ShutdownTestPeer;

    // Configuration
    DatabaseConfig config_;
    mutable std::atomic<uint64_t> logger_failures_{0};
    template<class Formatter>
    void LogDiagnostic(LogLevel level, std::string_view component, Formatter&& format) const noexcept {
        DiagnosticContext(config_.logger.get(), &logger_failures_)
            .Log(level, component, std::forward<Formatter>(format));
    }
    bool RecordWalFailure(const std::error_code& error, const char* operation);
    void CleanupFailedConstruction(int error) noexcept;
    bool LiveSstsHaveTrlCoverage(const std::string& data_directory,
                                 const std::vector<std::string>& live_buckets);
    // Declared before every owner of a logical fd: destroyed after WAL, TRL,
    // compaction pipelines, and the descriptor cache have drained and closed.
    std::shared_ptr<storage::Mount> storage_mount_;
    std::unique_ptr<FileNumberAllocator> file_numbers_;
    std::shared_ptr<PhysicalFileStats> physical_file_stats_ =
        std::allocate_shared<PhysicalFileStats>(
            TrackedHeapAllocator<PhysicalFileStats, TrackedHeapTag::kPhysicalFiles>{});
    std::unique_ptr<MemtableBudgetController> memtable_budget_;
    std::shared_ptr<MemtableRecyclers> memtable_recyclers_ =
        std::make_shared<MemtableRecyclers>();
    std::unique_ptr<MemtableShardPolicy> memtable_shard_policy_;
    size_t memtable_shard_limit_ = 1;
    size_t memtable_min_resident_bytes_per_shard_ = 0;
    size_t memtable_empty_entry_fixed_bytes_ = 0;
    bool memtable_standard_entry_fits_ = false;
    std::atomic<size_t> current_memtable_shards_{0};
    std::atomic<size_t> peak_memtable_shards_{0};
    std::atomic<uint64_t> memtable_shard_generations_{0};
    std::atomic<uint64_t> memtable_shard_grows_{0};
    std::atomic<uint64_t> memtable_shard_shrinks_{0};
    
    // Active MemtableSet (for writes)
    // Published for the hazard-slot fast path (acquire/release). Slow paths hold
    // active_set_mutex_ and may use relaxed ordering, being already serialised by
    // it. Atomic so a Put can read it without taking any lock.
    std::atomic<MemtableSet*> active_memtable_set_{nullptr};
    // Construct the next generation while the current one is still accepting
    // writes. MemtableSet construction initializes the fixed lookup geometry;
    // doing that under active_set_mutex_ made every loader queue behind the
    // rotating writer for about 10 ms. The prepared set owns an ordinary hard
    // budget reservation and receives its logical L0 ordinal only when it is
    // activated, so neither the memory ceiling nor generation order changes.
    std::thread memtable_prepare_thread_;
    mutable std::mutex memtable_prepare_mutex_;
    std::condition_variable_any memtable_prepare_cv_;
    std::unique_ptr<MemtableSet> prepared_memtable_set_;
    // Fitting single-shard appends share admission. Capacity changes, spanning
    // appends, snapshot fallback and ingestion exclude preparation before
    // acquiring a publication fence. An exclusive waiter stops new shared
    // admissions, so a stream of fitting appends cannot starve that boundary.
    std::shared_mutex batch_write_mutex_;
    // Fitting callers wait for shared admission without joining the exclusive
    // waiter census. Otherwise one capacity event can perpetuate exclusion.
    std::mutex batch_admission_mutex_;
    std::condition_variable batch_admission_cv_;
    std::atomic<size_t> batch_exclusive_waiters_{0};
    std::atomic<size_t> batch_shared_waiters_{0};
    std::atomic<bool> batch_write_active_{false};
    mutable std::mutex batch_state_mutex_;
    MemtableSet* preparing_batch_set_ = nullptr;
    MemtableSet* batch_empty_predecessor_ = nullptr;
    // At most one empty predecessor awaits short readers. It keeps its existing
    // pipeline reservation and is reported through batch_empty_predecessor_.
    std::unique_ptr<MemtableSet> retired_batch_empty_;
    std::atomic<bool> retired_batch_empty_pending_{false};
    std::function<void()> batch_prepared_test_hook_;
    std::function<void(uint64_t)> point_batch_publication_test_hook_;
    std::function<void(uint64_t)> snapshot_cut_test_hook_;
    size_t prepared_memtable_set_bytes_ = 0;
    size_t prepared_memtable_shards_ = 0;
    size_t requested_memtable_set_bytes_ = 0;
    size_t requested_memtable_shards_ = 0;
    bool memtable_prepare_requested_ = false;
    bool memtable_prepare_stop_ = false;
    std::exception_ptr memtable_prepare_error_;
    // Read-only transition drains partial flush cohorts without preallocating
    // another writer generation. Cleared by actual writer activity/activation.
    std::atomic<bool> cache_idle_write_drain_{false};
    std::atomic<size_t> cache_idle_retained_tail_bytes_{0};
    // Assigned at MemtableSet creation, before parallel flush completion can
    // reorder runs. Physical IDs are recyclable and are never an age source.
    std::atomic<uint64_t> next_l0_set_ordinal_{0};
    // Ingest/manual compaction close predecessors without waiting for SSTs. Generations
    // below this boundary cannot receive another memory owner; coflush tails
    // may dispatch and close their logical holes once existing owners retire.
    std::atomic<uint64_t> sealed_l0_before_{0};
    // Includes complete and in-flight physical L0 runs. Updated only at run
    // allocation/reopen boundaries, so it is off every per-record path.
    std::atomic<size_t> peak_l0_logical_runs_{0};
    // Current and peak fixed-point denominators for the inverse L0 admission
    // curve. 1000 means full speed; 1750 means 1/1.75 of the observed flush
    // rate. Updated at L0 allocation and scheduler scan boundaries, never per
    // record.
    std::atomic<uint64_t> l0_admission_divisor_milli_{1000};
    std::atomic<uint64_t> peak_l0_admission_divisor_milli_{1000};
    // ─── HAZARD SLOTS: writer admission WITHOUT shared cache lines ───
    //
    // MEASURED. Making active_set_mutex_ shared (c1ba5eb) bought +19.6% churn by
    // ending futex sleeps, but it left every Put doing FOUR atomic RMWs on TWO
    // shared cache lines: the rwlock's acquire+release, and inflight_writers_'
    // add+sub. At ~1M Puts/s across 8 cores a profile puts
    // pthread_rwlock_tryrdlock at 6.87% and pthread_rwlock_unlock at 7.81% --
    // ~15% of CPU in the lock fast path itself. An attribution run proved these
    // are NOT the memtable locks: cutting memtable probes 21x (via
    // AXIOM_MT_NEGFILTER) moved them not at all.
    //
    // DESIGN. Each writer thread announces the set it is using in its OWN
    // cache-line-padded slot, then validates against the published pointer. The
    // slot IS the in-flight indicator, so inflight_writers_ is subsumed, and a
    // set can never be retired while a slot names it -- so this also supplies
    // safe reclamation, which is what blocked a plain atomic-pointer fast path
    // (MemtableSet is delete'd, and this is C++17 with no atomic<shared_ptr>).
    //
    // Fast-path cost: two stores to a PRIVATE line plus one load of a read-mostly
    // line that stays cached in every core. No shared-line RMW at all.
    //
    // ORDER IS LOAD-BEARING, and getting it wrong loses rows silently (see
    // a2c903e). Announce THEN validate: a writer that validated before rotation
    // republished is in flight and rotation waits for its slot; a writer that
    // announces after republication validates against the new set and never
    // touches the old one. And a writer whose selection fails MUST clear its slot
    // BEFORE taking active_set_mutex_ -- otherwise rotation waits on the slot
    // while the writer waits on the mutex, which is a deadlock.
    // ─── READER SLOTS: remove active_set_mutex_ from the Get fast path ─────────
    //
    // WHY. Get took active_set_mutex_ EXCLUSIVELY, once per Get, for a pointer load
    // plus a refcount bump. RocksDB hit exactly this and documented that per-read
    // referencing of the memtable list "stopped RocksDB from scaling read throughput
    // beyond 8 cores" -- and this benchmark runs 8 reader threads. Their fix is a
    // thread-cached SuperVersion validated against a rarely-changing global version;
    // this is the same idea, reusing the hazard-slot mechanism c1ba5eb already proved
    // on the PUT path (+19.6% churn) rather than inventing a second one.
    //
    // NOT a shared_lock downgrade. That was tried 2026-07-31 and regressed on every
    // axis (churn -6.4%, meanR -12%, prefix +36%, window spread 5% -> 59%): shared
    // acquisition plus reader-writer fairness cost more than the exclusion it removed.
    //
    // SCOPE IS DELIBERATELY NARROW. The slot covers ONLY the load -> AddReader()
    // window, then hands off to the existing refcount and clears. It is held for
    // nanoseconds, not for the whole probe, so:
    //   - every existing reclamation invariant (readers_ / WaitForReaders) is intact;
    //   - retirement never waits on a reader that is actually probing.
    // Retirement must drain SLOTS BEFORE draining the refcount, because a slot holder
    // is about to increment that refcount. No new slot can name a set once it is no
    // longer published, which is what makes the drain terminate -- the same argument
    // the writer side uses.
    //
    // ANNOUNCE THEN VALIDATE, never the reverse: a2c903e lost rows silently by
    // getting an equivalent order wrong.
    mutable HazardSlotDomain<MemtableSet> reader_hazards_;
    // Block until no reader slot names this set. Terminates because the set is no
    // longer the published active set by the time anything retires it, so no new
    // announcement can validate against it, and every announced reader is one
    // refcount bump (or one abandoned retry) away from clearing.
    void WaitForReaderSlots(MemtableSet* target) const {
        reader_hazards_.WaitFor(target);
    }

    mutable HazardSlotDomain<MemtableSet> writer_hazards_;
    // Block until no slot names this set. Terminates because Lock() bars new
    // selections and every announced writer is one memtable store from clearing.
    void WaitForWriterSlots(MemtableSet* target) const {
        writer_hazards_.WaitFor(target);
    }
    // Before freeing a set that was ever active: no reader or writer slot may
    // name it and no reader may hold it. A seal waits for writer slots before it
    // swaps the active pointer, so a writer can announce the sealed set after
    // that wait, pass its active-pointer check, and still read IsLocked() from
    // it; freeing must wait for that slot too (TSan, wal_pipeline_handoff,
    // 2026-11-04: flush deleted a set a writer had just read).
    void WaitForMemtableSetUsers(MemtableSet* set) const {
        WaitForReaderSlots(set);
        WaitForWriterSlots(set);
        set->WaitForReaders();
    }

    // SHARED_MUTEX, not mutex: the Put fast path only READS this pointer and calls
    // SelectMemtable() (atomics only), so writers hold it SHARED and never queue on
    // each other. Rotation and first-set creation hold it EXCLUSIVELY, which
    // preserves the invariant WriterEnter depends on -- exclusive excludes shared,
    // so once rotation owns it no new writer can enter the set being sealed.
    // As a plain mutex this serialised every Put: 2.0-3.0 of 8 writer
    // thread-seconds per wall-second were spent asleep here.
    mutable std::shared_mutex active_set_mutex_;
    
    // Queue of MemtableSets awaiting flush, paired with their WAL file paths.
    // A deque so Get can iterate it (newest-first) — keys in rotated-but-unflushed
    // sets must stay readable.
    std::deque<std::pair<MemtableSet*, std::string>> flush_queue_;
    // Co-flush rendezvous. Flush workers move rotated sets here immediately,
    // keeping the public queue short, but do not start a singleton write while
    // ordinary co-flush is enabled. The next consecutive set closes the cohort
    // and one worker flushes the whole prefix as one physical L0 run. A forced
    // flush drains a final singleton. Protected by flush_queue_mutex_; every set
    // in this deque is also present in flushing_sets_ so reads remain visible.
    std::deque<std::pair<MemtableSet*, std::string>> coflush_pending_;
    // Sets popped by a flush worker and currently being written. Registered under
    // flush_queue_mutex_; unregistered (same mutex) after the run's metadata is
    // published and before deletion, so Get never sees a window where a key is
    // neither in memory nor on disk.
    std::vector<MemtableSet*> flushing_sets_;
    mutable std::mutex flush_queue_mutex_;
    // Read membership is independent of worker assignment. Each image owns
    // one reference per set; short probes pin the image instead of touching
    // the scheduler mutex or every set's shared reader count.
    struct ReadableMemory {
        using Sets = TrackedHeapVector<MemtableSet*, TrackedHeapTag::kSnapshotReaders>;
        explicit ReadableMemory(Sets entries) noexcept : sets(std::move(entries)) {
            for (auto* set : sets) set->AddReader();
        }
        ~ReadableMemory() { for (auto* set : sets) set->ReleaseReader(); }
        static void* operator new(size_t bytes) {
            void* p = ::operator new(bytes);
            RecordTrackedHeapAllocation(TrackedHeapTag::kSnapshotReaders, p, bytes);
            return p;
        }
        static void operator delete(void* p) noexcept {
            RecordTrackedHeapDeallocation(TrackedHeapTag::kSnapshotReaders, p, sizeof(ReadableMemory));
            ::operator delete(p);
        }
        const Sets sets;
    };
    using ReadableMemoryDomain = HazardSnapshot<ReadableMemory>;
    ReadableMemoryDomain readable_memory_;
    // All preparation/commit pairs are serialized by flush_queue_mutex_.
    // Preparation can throw; Commit allocates nothing and precedes withdrawal
    // of the active owner or destruction of a completed set.
    ReadableMemoryDomain::PreparedPublication PrepareReadableMemoryLocked(
        MemtableSet* add, MemtableSet* const* remove = nullptr, size_t count = 0);
    ReadableMemoryDomain::PreparedPublication PrepareEmptyReadableMemoryLocked();
    // Write backpressure: lock-free mirror of flush_queue_.size() so Put's
    // fast path never touches flush_queue_mutex_; cv wakes stop-stalled
    // writers when a flush worker pops (and on shutdown).
    std::atomic<size_t> flush_queue_len_{0};
    // Exact number of rotated sets not yet destroyed, whether queued, waiting
    // for an L0 id, or actively flushing. Incremented at ownership transfer to
    // flush_queue_; decremented by FlushMemtableSets' scope guard on every exit.
    std::atomic<size_t> immutable_memtable_sets_{0};
    std::atomic<size_t> peak_immutable_memtable_sets_{0};
    std::condition_variable flush_backlog_cv_;
    // ForceFlush must drain a partial generation even when it cannot complete
    // a fused K-way promotion. Flush workers consult this before holding a
    // bounded queue tail for the compaction worker.
    std::atomic<bool> force_flush_active_{false};
    std::atomic<uint64_t> fused_l0_promotions_{0};
    std::atomic<uint64_t> upper_cohort_fusions_{0};
    std::atomic<uint64_t> exact_cohort_carries_{0};
    std::atomic<uint64_t> exact_carry_lookahead_decisions_{0};
    std::atomic<uint32_t> exact_carry_largest_committed_source_tier_{0};
    std::atomic<uint64_t> coalesced_l0_flushes_{0};
    std::atomic<uint64_t> coalesced_l0_input_sets_{0};
    std::atomic<uint64_t> coalesced_l0_max_batch_{0};
    // Compaction backlog signal for run-count backpressure: max over tiers of
    // (complete runs * 100 / that tier's merge trigger). 100 == exactly at trigger.
    // Published by TryCompactOneTier, which already walks every tier computing both
    // numbers on each poll, so maintaining this costs nothing. The Put fast path reads
    // one relaxed atomic -- it must NOT call GetCompleteRunsInTier, which allocates a
    // vector per tier. Staleness is bounded by compaction_poll_ms, which is fine for
    // backpressure, and stop-waiters use a timed wait so a missed notify degrades to a
    // re-check instead of a hang.
    std::atomic<uint32_t> tier_runs_pct_{0};
    // One service clock, with bounded prepaid time and diagnostics per writer.
    BatchedWritePacer write_pacer_;
    // Aggregate completion-backed flush service rate. One global pacing clock
    // needs the sum of concurrent service, not an EWMA of individual job rates.
    // The estimator counts eligible-flush busy time once, excluding preceding
    // L0/geometry waits, and credits bytes only after successful publication
    // and source retirement. Its fixed scalar
    // state is serialized only at flush start/end; Put never takes this mutex.
    std::mutex flush_service_mutex_;
    detail::FlushServiceRateEstimator flush_service_rate_;
    std::atomic<uint64_t> observed_flush_bps_{0};
    // Per-job flush service rate (see FlushServiceRateEstimator::Sample::job_bps).
    std::atomic<uint64_t> observed_flush_job_bps_{0};
    // Silence still decays the estimate toward the configured floor. Use the
    // latest successful job duration directly: bytes from ONE flush divided by
    // an AGGREGATE rate would spuriously shorten this period by concurrency.
    std::atomic<uint64_t> flush_bps_period_ns_{0};
    std::atomic<uint64_t> flush_bps_stamp_ns_{0}; // last successful retirement
    
    // Background flush threads
    mutable IoRetryContext shutdown_io_;
    std::atomic<bool> shutdown_complete_{false};
    std::mutex terminal_compaction_memory_mutex_;
    std::vector<MemtableBudgetController::WorkspaceReservation> terminal_compaction_memory_;
    std::unique_ptr<FlushSortExecutor> flush_sort_executor_;
    std::vector<std::thread> flush_threads_;
    // Separate from worker termination: close must still flush, finish admitted
    // jobs and perform required promotions. Published under compacting_mutex_
    // before any close-time wait; stale optional plans cannot cross this gate.
    std::atomic<bool> optional_compaction_closed_{false};
    std::atomic<bool> shutdown_flag_;
    std::atomic<bool> routing_state_requires_reopen_{false};

    // Background size-tiered compaction threads (num_compaction_threads, tiered mode only)
    // Coordinators select/claim logical merges. Their range work runs on the
    // one bounded executor below, so several eligible tiers cannot each spawn
    // their own unbounded partition fan-out.
    std::unique_ptr<CompactionExecutor> compaction_executor_;
    std::vector<std::thread> compaction_threads_;
    // Bucket IDs currently consumed as inputs by an in-flight merge (so concurrent workers
    // never pick the same run twice). Guarded by compacting_mutex_.
    std::set<uint32_t> compacting_ids_;
    // In-flight merge redirection map (guarded by compacting_mutex_):
    // pending output bucket number -> input bucket numbers. A TRLMap route can
    // point at a merge OUTPUT long before that output registers (routes move
    // per-key, insert-before-remove); a reader resolving such a candidate
    // redirects to the still-published INPUT runs — O(k) targeted probes
    // instead of the full recency walk (measured: wasted probes climbed
    // 0.45->2.7/get across one 2-minute merge without this). Registered at
    // output allocation, erased at unclaim.
    // The output is probed first. If its currently published seal snapshot
    // does not contain the key, Get probes these still-published inputs in
    // recency order. This fallback is required even after the output has a
    // RunSeqRange: eager sealing publishes a PARTIAL output, so "registered"
    // does not mean the snapshot covers every route that can alias its id.
    // The map is bounded by in-flight merges and each vector by that merge's
    // input count; it disappears atomically with commit/unclaim.
    std::unordered_map<uint16_t, std::vector<uint16_t>> pending_merge_outputs_;
    // Source tiers with a merge in flight. ONE MERGE PER SOURCE TIER, which is what
    // makes the tier cap enforceable without any reservation bookkeeping: in size-tiered
    // compaction tier i is the sole producer into tier i+1, so if at most one merge runs
    // from tier i then at most one unregistered output exists for tier i+1, and checking
    // tier i+1's backlog before starting is exact rather than racy.
    //
    // Concurrency is not lost -- merges from DIFFERENT tiers still overlap (up to one
    // per tier, matching the inflight 2-4 observed), and in_flight_compactions_ was
    // already capped near that by tier eligibility. The case this rules out is two
    // merges from the SAME tier, which only becomes possible once a tier has 2k runs,
    // i.e. only in the debt state the invariant forbids -- with the single exception of
    // tier 0, whose backlog can refill from flushes while its merge is in flight.
    std::unordered_set<uint32_t> merging_tiers_;
    // Pending FLUSH buckets (guarded by compacting_mutex_): routes are
    // inserted while the run is written, metadata publishes moments later.
    // Every key in that window is memtable-resident (active/queued/flushing
    // sets are searched before any bucket probe), so a candidate pointing at
    // a pending flush bucket carries nothing a reader needs — resolution
    // SKIPS it at memory cost instead of treating it as a transition.
    std::set<uint16_t> pending_flush_buckets_;
    mutable std::mutex compacting_mutex_;  // mutable: TierHasRoomFor is a const query
    std::mutex manual_compaction_mutex_;
    std::atomic<bool> manual_compaction_active_{false};
    // In-flight merges (for quiescence checks in tests/shutdown)
    std::atomic<size_t> in_flight_compactions_{0};
    // Actual merge windows, from the first authoritative route mutation until
    // the old physical inputs are safe to unlink. Unlike
    // in_flight_compactions_, this excludes scheduler setup and directly proves
    // whether merge construction/I/O overlaps across disjoint tiers.
    std::atomic<uint64_t> active_compaction_work_{0};
    std::atomic<uint64_t> peak_compaction_work_{0};
    // The only cross-tier serialization left after route-window parallelism:
    // short resolver visibility transitions. Totals make it possible to verify
    // that time is spent in merge I/O rather than waiting on this boundary.
    std::atomic<uint64_t> route_visibility_transitions_{0};
    std::atomic<uint64_t> route_visibility_wait_ns_{0};
    std::atomic<uint64_t> route_visibility_hold_ns_{0};
    std::atomic<uint64_t> retired_reader_wait_ns_{0};
    std::atomic<uint64_t> geometric_deepenings_{0};
    // Invalidates tier snapshots computed by another compaction scheduler
    // before a depth change. The mutation itself is serialized by
    // compacting_mutex_ + tier_grow_mutex_.
    std::atomic<uint64_t> tier_geometry_epoch_{0};
    // Once a deepest-fold worker observes the structural ownership trigger,
    // stop admitting new compactions until already claimed work drains and
    // the depth mutation can become exclusive. Without this gate, a busy set
    // of disjoint workers can keep in_flight_compactions_ perpetually nonzero
    // and starve a valid deepening boundary.
    std::atomic<bool> geometric_deepening_pending_{false};
    // Realized output/inputs entry ratio of the last merge INTO each tier
    // (dedup factor), indexed by output tier. Birth-time sizing uses it so
    // slot count and fp field both reflect what actually arrives, not the
    // dedup-blind input sum: projecting n_res+n_batch (120M) busted the fp
    // budget the actual resident (103M) fits (silent ceil), and sum-sized
    // slots left the bottom at fill 0.186 vs the 0.785 optimum (+4 b/e in
    // chunk tables). 0.0 = no history yet; callers treat <=0 as 1.0
    // (conservative). The governor's widen is the safety net for
    // underestimates -- that is its designed role.
    std::array<std::atomic<double>, 16> tier_dedup_ratio_{};
    // Serializes on-demand tier creation (TRLMap AddLevel + allocator AddTier must
    // appear atomic to other workers).
    std::mutex tier_grow_mutex_;
    bool geometric_deepening_enabled_ = false;
    // v2 inserts an empty k_general tier immediately below L0 and logically
    // shifts every immutable physical tier down. v1 tail-inserted a K=2 tier
    // and regraded emptied predecessors; it remains supported for reopen.
    bool geometric_front_insertion_enabled_ = false;
    // A front insertion is authorization for one exact deepest cohort to fold
    // into the bottom. Until that cohort's max sequence disappears, it must
    // not authorize another empty front tier. Persisted in layout.meta; when
    // the TRL layout log wins a crash race, recovery reconstructs it from the
    // still-live deepest markers before workers start.
    std::optional<uint64_t> front_deepening_source_max_seq_;
    // Population-derived K high-water persisted with the logical layout.
    // Front insertion records the contract already required at publication;
    // tier depth itself is never allowed to advance it.
    uint32_t front_regeneration_keff_floor_ = 0;
    // Full population of the K-general tier immediately below L0, measured
    // from the displaced pre-insertion tier and scaled by the structural
    // fanout ratio. Deeper tier lifetime capacities are derived by multiplying
    // their geometric fanouts. This prevents one-run birth followed by O(N)
    // quotient-table doubling at every additional run.
    uint64_t front_leaf_capacity_entries_ = 0;
    bool front_layout_recovered_ahead_ = false;
    uint32_t bottom_routing_level_ = 0;
    // Serializes empty-L0 generation grading with fresh-value width birth.
    // Without this, parallel flush workers can publish a bucket at the old K
    // while another worker is still resizing the empty level.
    std::mutex trl_generation_birth_mutex_;
    
    // Counter for in-flight flushes (incremented when popping from queue, decremented when flush completes)
    std::atomic<size_t> in_flight_flushes_;
    std::condition_variable flush_complete_cv_;
    mutable std::mutex flush_complete_mutex_;
    // ARCH V2 phase 1: event-driven pipeline joints. Every handoff used to be a
    // sleep-poll (flush workers 10ms, tier-0 gate 1ms, id retry 10ms, compaction
    // 50ms); with 2.6-4.6 of 8 cores busy and the device at 55-60%, those poll
    // intervals were dead time at every stage boundary and ~6% of on-CPU samples
    // were the scheduler churn they generate (docs/architecture_v2.md). The CVs
    // below carry the wakeups; every wait keeps its old poll interval as a
    // TIMEOUT fallback, so a missed notify degrades to exactly the old behavior
    // rather than a hang.
    // Signaled when tier-0 capacity may have been freed (a merge committed and
    // released its input ids). Waiters: the flush gate and the L0 id-allocation
    // retry loop in FlushMemtableSets.
    std::condition_variable tier_ids_cv_;
    mutable std::mutex tier_ids_mutex_;
    // Signaled when compaction-relevant state changed (a flush published a new
    // tier-0 run; a merge committed and may have made the next cascade step
    // eligible). Waiters: CompactionWorkerThread between empty polls.
    std::condition_variable compaction_cv_;
    mutable std::mutex compaction_cv_mutex_;

    // ARCH V2 phase 3 tranche 2: read-side FD CACHE. Every page read was
    // open/lseek/read/close on an O_DIRECT fd -- 4 syscalls per 4KB, with
    // open() paying a full path walk (device bracketed at 52us/4KB @qd1, so
    // syscall overhead was a real fraction of read latency). Cached fds +
    // pread make it ONE syscall per page.
    //
    // Keep every acquired live file cached. There is no capacity limit or
    // capacity-based eviction: descriptor metadata scales with physical files,
    // not records, and the data-page cache has its own independent budget.
    // A fixed 8,192-entry limit thrashed at 5B records and turned raw-pool
    // descriptor reclamation into a read-side lock convoy.
    //
    // The design is dictated by two hazards:
    //  - FD-NUMBER REUSE: if retirement close()s an fd another reader is about
    //    to pread, the kernel can hand that number to an unrelated open() and
    //    the pread silently reads the WRONG FILE. Entries are therefore
    //    REFCOUNTED: Acquire pins under the shard lock, pread happens
    //    unpinned-of-locks, Release unpins; retirement only marks the
    //    entry doomed and the LAST unpinner closes. A pinned fd is never
    //    closed, so a live pread can never alias a recycled number.
    //  - UNLINKED-FILE RETENTION: a cached fd keeps a deleted run's blocks
    //    allocated. RetireBucketMetadataLocked drops the bucket's entries when
    //    the run leaves the map, and the retirement barrier drops again after
    //    old readers drain (an old lease can acquire an fd between those two
    //    points), so retention is bounded by in-flight reads. (Reading an
    //    unlinked run through a still-pinned
    //    fd is SAFE: candidates probe newest-first and the merge output's
    //    routes are inserted before the inputs' are removed, so a hit lands
    //    on the newer copy first; the stale run can only serve a key it
    //    legitimately held at merge time.)
    struct FdCache {
        struct Key {
            uint64_t bucket_incarnation = 0;
            uint64_t sstable_id = 0;

            bool operator==(const Key& other) const {
                return bucket_incarnation == other.bucket_incarnation &&
                       sstable_id == other.sstable_id;
            }
        };
        struct KeyHash {
            size_t operator()(const Key& key) const {
                uint64_t x = key.bucket_incarnation;
                x ^= key.sstable_id + 0x9E3779B97F4A7C15ull +
                     (x << 6) + (x >> 2);
                x ^= x >> 30;
                x *= 0xBF58476D1CE4E5B9ull;
                x ^= x >> 27;
                x *= 0x94D049BB133111EBull;
                x ^= x >> 31;
                return static_cast<size_t>(x);
            }
        };
        struct Ent {
            int fd = -1;
            int refs = 0;          // pins; guarded by the shard mutex
            bool doomed = false;   // closed by the last releaser
            uint64_t bucket_number = 0;  // retirement group; not cache identity
        };
        struct Shard {
            std::mutex mu;
            std::unordered_map<Key, Ent*, KeyHash> map;
        };
        static constexpr size_t kShards = 16;
        std::array<Shard, kShards> shards;

        static size_t ShardOf(const Key& key) {
            return KeyHash{}(key) & (kShards - 1);
        }

        // Returns a PINNED entry (caller must Release), or nullptr if open failed.
        Ent* Acquire(const Key& key, uint64_t bucket_number, const char* path) {
            Shard& s = shards[ShardOf(key)];
            std::lock_guard<std::mutex> lk(s.mu);
            auto it = s.map.find(key);
            if (it != s.map.end()) { it->second->refs++; return it->second; }
            int fd = axiom::storage::open(path, O_RDONLY | O_DIRECT);
            if (fd < 0) return nullptr;
            Ent* ent = new Ent{fd, 1, false, bucket_number};
            s.map.emplace(key, ent);
            return ent;
        }
        void Release(const Key& key, Ent* ent) {
            Shard& s = shards[ShardOf(key)];
            std::lock_guard<std::mutex> lk(s.mu);
            if (--ent->refs == 0 && ent->doomed) { axiom::storage::close(ent->fd); delete ent; }
        }
        void DropFile(const Key& key) {
            Shard& s = shards[ShardOf(key)];
            std::lock_guard<std::mutex> lk(s.mu);
            const auto found = s.map.find(key);
            if (found == s.map.end()) return;
            Ent* entry = found->second;
            if (entry->refs == 0) { axiom::storage::close(entry->fd); delete entry; }
            else entry->doomed = true;
            s.map.erase(found);
        }
        void DropIncarnation(uint64_t incarnation) {
            for (auto& s : shards) {
                std::lock_guard<std::mutex> lk(s.mu);
                for (auto it = s.map.begin(); it != s.map.end();) {
                    if (it->first.bucket_incarnation != incarnation) { ++it; continue; }
                    if (it->second->refs == 0) { axiom::storage::close(it->second->fd); delete it->second; }
                    else it->second->doomed = true;
                    it = s.map.erase(it);
                }
            }
        }
        // Doom (or close, if unpinned) every entry of `bucket`; called when a
        // run's metadata is retired. Also used with doom-only semantics for a
        // read error (possible truly-stale fd).
        void DropBucket(uint64_t bucket_number) {
            for (auto& s : shards) {
                std::lock_guard<std::mutex> lk(s.mu);
                for (auto it = s.map.begin(); it != s.map.end();) {
                    if (it->second->bucket_number == bucket_number) {
                        if (it->second->refs == 0) { axiom::storage::close(it->second->fd); delete it->second; }
                        else it->second->doomed = true;
                        it = s.map.erase(it);
                    } else ++it;
                }
            }
        }
        ~FdCache() {
            for (auto& s : shards)
                for (auto& kv : s.map) { axiom::storage::close(kv.second->fd); delete kv.second; }
        }
    };
    std::shared_ptr<FdCache> fd_cache_ = std::make_shared<FdCache>();
    // Optional page cache (DatabaseConfig::page_cache_bytes). Keyed by the
    // FdCache's file identity plus page offset; see include/page_cache.h.
    std::shared_ptr<SharedPageCache> page_cache_;
    // Started last, stopped before shutdown's flush/drain boundary. No sampler
    // holds a database mutex while changing cache capacity or taking admission.
    std::thread page_cache_thread_;
    std::mutex page_cache_thread_mutex_;
    std::condition_variable page_cache_thread_cv_;
    bool page_cache_thread_stop_ = false;
    uint64_t cache_retired_memtable_bytes_ = 0;  // flush_queue_mutex_
    std::atomic<uint64_t> cache_fill_bps_{0}, cache_drain_bps_{0};
    std::atomic<size_t> cache_target_bytes_{0}, cache_write_headroom_bytes_{0};
    void PageCacheThreadMain();
    std::error_code StopPageCacheThread();
    bool SamplePipelineCache(PipelineCachePolicy::Sample& sample) const;
    bool TryReleaseIdleWritePipeline(uint64_t observed_write_sequence);
    bool TryRearmIdleWritePipeline();
    static uint64_t CacheMemtableBytes(const MemtableSet* set);
    // Serialized by bucket_metadata_mutex_. Zero is reserved for metadata that
    // has not yet crossed the publication boundary.
    uint64_t next_fd_cache_incarnation_ = 1;
    
    // Bucket ID allocator: bounded pool, marker-based recency, next-seq for L0
    std::unique_ptr<BucketIdAllocator> bucket_id_allocator_;

    // WAL for durability (one per active memtable set)
    std::unique_ptr<WAL> wal_;
    std::unique_ptr<WalFlushCoverage> wal_flush_coverage_;
    // Path of the WAL segment currently accepting appends. Guarded by
    // wal_mutex_, and it MUST stay that way: CreateNewWAL is a SECOND writer of
    // both this field and next_wal_id_ (it decides whether to reuse an existing
    // empty segment, else mints the next id itself), so wal_mutex_ is what makes
    // "pick an id, name the file, publish the name" one atomic decision between
    // the two. Publishing it lock-free instead let a rotation and a CreateNewWAL
    // race: lost update, and the segment the drainer creates diverges from the
    // one the flush queue recorded. MEASURED cost of that race: single-writer
    // load 918k -> 593k puts/s, L0 bsp stuck at 18-19 instead of widening to 22,
    // read amp 0.33 -> 1.0+. Taking wal_mutex_ on the rotation path is a real
    // 137.9ms stall (rotsub walpath) and still needs fixing, but the fix has to
    // move the DECISION off the rotation path, not remove its mutual exclusion.
    std::string current_wal_file_path_;

    // Decoupled WAL write path (docs/wal_design.md): writers enqueue into a
    // bounded MPSC ring (Vyukov cells) and never touch the file; a single
    // drainer thread feeds the existing WAL::Append. Ring is fixed-size by
    // design — a full ring stalls producers, which is the WAL's bounded
    // backpressure. Rotation rides the ring as a marker cell so every entry
    // lands in its memtable set's file by ring order.
    static constexpr size_t kWalRingCells = 1u << 15;   // x256B = 8 MB, fixed
    static constexpr size_t kWalCellPayload = 232;
    struct alignas(64) WalRingCell {
        std::atomic<uint64_t> seq;   // Vyukov cell sequence
        uint64_t op_seq;             // global sequence number of the entry
        uint16_t key_len;
        uint16_t value_len;
        uint8_t kind;                // 0 = entry, 1 = rotate (payload = new path)
        uint8_t payload[kWalCellPayload];
    };
    // Producers modify enqueue_position on every Put while the drainer modifies
    // dequeue_position for every consumed entry. Keeping the cursors as adjacent
    // scalar members made those independent writes share a cache line, adding a
    // producer<->consumer ownership transfer to the already-contended producer
    // fetch_add. The wrapper sizes make separation a compile-time invariant,
    // rather than relying on incidental Database member layout.
    struct alignas(64) WalRingProducerCursor {
        std::atomic<uint64_t> position{0};
    };
    struct alignas(64) WalRingConsumerCursor {
        uint64_t position = 0;
    };
    static_assert(sizeof(WalRingProducerCursor) == 64);
    static_assert(sizeof(WalRingConsumerCursor) == 64);
    std::unique_ptr<WalRingCell[]> wal_ring_;
    WalRingProducerCursor wal_ring_enq_;
    WalRingConsumerCursor wal_ring_deq_;  // drainer-only
    std::thread wal_drain_thread_;
    Status EnqueueWalBatch(const WriteOptions&, const WriteBatch&, uint64_t first, uint64_t* mark);
    Status WaitForWal(uint64_t mark);
    void RememberWalError(int error);
    std::atomic<uint64_t> wal_sync_wanted_{0}, wal_durable_before_{0};
    uint64_t wal_drained_before_ = 0; // complete frames only, protected by wal_mutex_
    uint64_t wal_published_before_ = 0; // prefix captured by a pending/active sync, wal_mutex_
    uint64_t wal_sync_before_ = 0;
    std::string wal_last_retired_path_; // wal_mutex_: latest FIFO retirement dependency
    std::string wal_sync_retired_path_; // wal_sync_mutex_: prepared request
    std::condition_variable wal_durable_cv_, wal_drain_cv_;
    std::mutex wal_drain_mutex_;
    std::atomic<int> wal_error_{0};
    std::atomic<bool> wal_replaying_{false};
    std::atomic<uint64_t> wal_covered_before_{0};
    std::mutex wal_coverage_mutex_;
    void AdvanceWalCoverage();
    void ReplayWal(const std::vector<std::string>& paths);
    size_t MaximumWalPayload() const;
    std::function<void()> wal_before_sync_test_hook_;
    std::function<void()> wal_before_coverage_test_hook_;
    friend struct WalDurabilityTestPeer;
    // Periodic durability barriers must not run on the sole WAL drainer. On a
    // device with ~10 ms fsync latency, doing so leaves the bounded ring without
    // a consumer for most of the run and serializes every producer behind it.
    // The drainer writes buffered bytes, duplicates the current descriptor, and
    // hands that stable inode reference to this single-flight sync worker.
    std::thread wal_sync_thread_;
    // Asynchronous WAL retirement: the drainer swaps in a new WAL and hands
    // the previous one here for footer + fsync + close, so the ring is never
    // parked behind two device flushes and a pipeline teardown per rotation.
    std::thread wal_retire_thread_;
    std::mutex wal_retire_mutex_;
    std::condition_variable wal_retire_cv_;
    std::deque<std::unique_ptr<WAL>> wal_retire_queue_;
    std::unordered_set<std::string> wal_retiring_paths_;
    bool wal_retire_stop_ = false;
    std::atomic<uint64_t> wal_rotations_{0}, wal_rotate_ns_{0}, wal_barrier_publish_ns_{0},
        wal_retire_ns_{0}, wal_retire_max_depth_{0}, wal_retired_{0};
    // Pipeline completion mark the pending barrier must await before fsync.
    uint64_t wal_sync_mark_ = 0;
    uint64_t wal_sync_append_end_ = 0; // exact page-aligned prefix of the captured file
    std::shared_ptr<WalWritePipeline> wal_sync_pipeline_;
    void WalRetireThreadMain();
    void EnqueueWalRetire(std::unique_ptr<WAL>& wal);
    // A failed queue allocation cannot destroy a WAL still borrowed by jobs.
    // Only the first failure can fill this slot; failed draining never rotates.
    std::unique_ptr<WAL> wal_failed_retire_;
    void WaitWalRetired(const std::string& path);
    void StopWalRetireThread();
    std::mutex wal_sync_mutex_;
    std::condition_variable wal_sync_cv_;
    int wal_sync_fd_ = -1;
    bool wal_sync_pending_ = false;
    bool wal_sync_stop_ = false;
    std::atomic<bool> wal_sync_busy_{false};
    std::atomic<uint64_t> wal_sync_requests_{0};
    std::atomic<uint64_t> wal_sync_completions_{0};
    std::atomic<uint64_t> wal_sync_busy_skips_{0};
    std::atomic<uint64_t> wal_sync_errors_{0};
    // Periodic malloc_trim worker (see malloc_trim_interval_ms).
    std::thread malloc_trim_thread_;
    void MallocTrimThreadMain();
    // Merge-smoothing diagnostics (measurement only, one line per second):
    // ingest, background bytes, keep-up floor, caller slack and the bottom
    // hold's inputs. Nothing here gates or reorders any work.
    // Ready-request pressure selection uses the live caller gauge, not the
    // older idle-time rate law. Avoid four clocks per call for an unused signal.
    CallerSlack caller_slack_{
        IoScheduler::Instance().mode() != IoScheduler::Mode::kPressure};
    mutable IoScheduler::PressurePipeline pressure_pipeline_;
    std::mutex foreground_load_mutex_;
    ForegroundLoad foreground_load_;
    CallerSlack::Totals foreground_load_callers_{};
    uint64_t foreground_load_ns_ = 0, foreground_load_writes_ = 0, foreground_load_reads_ = 0;
    std::thread smoothing_sample_thread_;
    std::mutex smoothing_sample_mutex_;
    std::condition_variable smoothing_sample_cv_;
    void SmoothingSampleThreadMain();
    void StopSmoothingSampleThread();
    bool RollingPreterminalMass(uint64_t* reference_pages, uint64_t* cohort_pages) const;
    std::atomic<bool> wal_drain_stop_{false};
    void WalRingEnqueue(uint8_t kind, const uint8_t* key, size_t key_len,
                        const uint8_t* value, size_t value_len, uint64_t op_seq);
    bool TryWalRingEnqueue(uint8_t kind, const uint8_t* key, size_t key_len,
                           const uint8_t* value, size_t value_len, uint64_t op_seq);
    void WalDrainThreadMain();
    void WalSyncThreadMain();
    bool TryScheduleWalSync();
    bool PrepareWalSync(int& fd, uint64_t& mark, uint64_t& append_end, std::shared_ptr<WalWritePipeline>& pipeline,
                        uint64_t& before, std::string& retired_path);
    void StopWalSyncThread();
    // Rotation, async flavor: pre-generates the next WAL path (so callers pair
    // {set, old path} exactly as before), updates current_wal_file_path_, and
    // enqueues the ROTATE marker. Always a fresh path — the old "reuse empty
    // file" branch is unsound once file open/close is asynchronous (shared
    // inode with the flush worker's post-flush delete).
    void RotateWALAsync();
    mutable std::mutex wal_mutex_;
    
    // Global sequence number generator (atomic for thread safety)
    std::atomic<uint64_t> next_sequence_number_;
    WriteSequenceDomain write_sequences_;
    SnapshotRegistry snapshots_;
    // Only calls overlapping an unfinished boundary may share its registration.
    // Non-fencing groups validate the captured clock before each join; guarded
    // groups close before releasing their fence. Completed cuts are never
    // cached for later callers. Waiters own the group independently.
    struct SnapshotGroup {
        std::mutex mutex;
        std::condition_variable cv;
        Snapshot snapshot;
        std::exception_ptr failure;
        // Guarded by snapshot_group_mutex_, independently of delivery.
        std::optional<uint64_t> captured_before;
        bool ready = false;
    };
    std::mutex snapshot_group_mutex_;
    std::shared_ptr<SnapshotGroup> snapshot_group_;
    Snapshot CreateSnapshot(const std::shared_ptr<SnapshotGroup>& group);
    void CloseSnapshotGroup(const std::shared_ptr<SnapshotGroup>& group);
    
    // WAL ID counter for generating unique WAL file names
    std::atomic<uint64_t> next_wal_id_;
    
    // WAL file metadata: filename -> (first_seq, last_seq)
    // Loaded on startup, updated as WAL files are created/closed
    std::map<std::string, std::pair<uint64_t, uint64_t>> wal_metadata_;
    mutable std::mutex wal_metadata_mutex_;
    
    // Bucket metadata: bucket_id -> BucketMetadata
    // Loaded on startup, updated when new buckets are created
    // Values are IMMUTABLE and refcounted (RocksDB's SuperVersion pattern, in
    // miniature): a reader resolves its candidates under a brief shared lock,
    // copies out the shared_ptrs, RELEASES the lock, and only then does I/O.
    // Before this, Get held bucket_metadata_mutex_ shared across every O_DIRECT
    // page read, so the lock's hold time was a disk distribution (p99.9 25ms,
    // max 100ms) — which starved exclusive publishers for 57-70s during drains
    // and, via AdaptiveSetBytes, put that tail inside the rotation critical
    // section. RocksDB states the rule as: never do disk I/O under the mutex.
    // Nothing mutates a published BucketMetadata in place, which is what makes
    // handing readers a const pointer sound.
    // KEYED BY BUCKET NUMBER, not by the "bucket-NNNN" string. This is on the Get
    // hot path: every candidate probe used to build a std::string and then walk a
    // red-black tree with STRING comparisons and pointer chasing. Bucket ids come
    // from a bounded pool [0, max_bucket_id], so an integer hash map is O(1) with
    // one cache miss and no allocation. On-disk names are unchanged -- this is
    // purely the in-memory index, and callers that need the string form (logging,
    // paths) convert at the point of use via BucketIdToString.
    using BucketMetadataPtr = std::shared_ptr<const BucketMetadata>;
    using BucketMetadataMapValue =
        std::pair<const uint16_t, BucketMetadataPtr>;
    using BucketMetadataMapAllocator =
        BucketMetadataAllocator<BucketMetadataMapValue>;
    absl::flat_hash_map<uint16_t, BucketMetadataPtr,
                        absl::Hash<uint16_t>, std::equal_to<uint16_t>,
                        BucketMetadataMapAllocator> bucket_metadata_;
    using RangeRunMapValue = std::pair<const uint16_t, RangeTombstoneImage::Ptr>;
    absl::flat_hash_map<uint16_t, RangeTombstoneImage::Ptr,
        absl::Hash<uint16_t>, std::equal_to<uint16_t>,
        TrackedHeapAllocator<RangeRunMapValue, TrackedHeapTag::kRangeTombstones>>
        range_tombstone_runs_; // Only marker-owning runs; metadata mutex.
    // Commit-window redirects used while packed routes move from consumed
    // levels into a compacted output. Bounded by merge-input count; protected
    // by bucket_metadata_mutex_.
    absl::flat_hash_map<uint16_t, uint16_t> bucket_route_redirects_;
    struct BucketRangeRedirect {
        uint16_t output = 0;
        BucketMetadataRanges ranges;
    };
    // Bounded by active compactions x partition count, never by entries. It
    // lets stale source fingerprints reach already-sealed destination ranges
    // while source SST prefixes retire physically; TRLMap itself is unchanged.
    absl::flat_hash_map<uint16_t, BucketRangeRedirect>
        bucket_route_range_redirects_;
    // Streaming seals retain their input files until terminal retirement.
    // Scans may skip covered input ranges immediately, but point resolution
    // must not acquire the fragment-retirement redirect's range-walk cost.
    // One numeric binding per active merge input; ranges belong to the leased
    // immutable output image, not to copies or per-key routing state here.
    absl::flat_hash_map<uint16_t, uint16_t> bucket_scan_range_redirects_;
    // Sum of num_pages() over every published run, maintained incrementally so
    // AdaptiveSetBytes() needs neither the lock below nor an O(runs) scan.
    // MEASURED 2026-07-26: computing it by scanning under a shared_lock put
    // bucket_metadata_mutex_ INSIDE the rotation critical section, which is
    // itself under the global active_set_mutex_ — so a rotating writer waited on
    // reader disk I/O while every other writer waited on it (rotation avg
    // 19.9ms / max 105.6ms, put max 134ms). Publish/retire go through
    // PublishBucketMetadataLocked/RetireBucketMetadataLocked, which move the map
    // entry and this counter together; that lockstep is what makes an
    // incremental counter safe where a cache would drift.
    std::atomic<uint64_t> disk_pages_total_{0};
    // Conservative upper bound over every published point/range mutation,
    // including retired runs. Updated before metadata becomes discoverable.
    // Conflict checks newer than this bound need only their pinned memtables.
    std::atomic<uint64_t> published_record_max_seq_{0};
    // Writer/administrative serialization. Foreground readers use the immutable
    // published view below and never acquire this mutex.
    mutable std::shared_mutex bucket_metadata_mutex_;
    // Diagnostic active-call counts only. Physical files belong to immutable
    // metadata views; compaction never waits on this recycled routing domain.
    std::array<std::atomic<uint32_t>, 1u << 16> bucket_reader_refs_{};
    // Compatibility boundary for the old resolver oracle in verification
    // builds and directed tests. Production readers and writers use immutable
    // publication/hazard selection and do not acquire this mutex.
    mutable std::shared_mutex routed_resolver_lifetime_mutex_;
    
    // TRLMap for key-to-bucket mapping (Temporally-Regenerative Lookahead map)
    // Default bitSpaceSize: 2^24 (16,777,216)
    std::unique_ptr<TRLMap> trl_map_;
    mutable std::atomic<uint64_t> stat_gets_{0};
    mutable std::atomic<uint64_t> stat_bucket_probes_{0};
    mutable std::atomic<uint64_t> stat_probe_misses_{0};
    // Disjoint owners: ReadBucketPage charges point misses; ReadScanPages
    // charges scan results. Reuse each path's existing atomic update rather
    // than adding another hot-path counter. In particular, a scan must never
    // count as competing point-read demand in the optional-fold policy.
    mutable std::atomic<uint64_t> stat_get_page_reads_{0};
    // Policy inputs, not optional diagnostics: completed physical requests and
    // their service time after scheduler admission, local to this database.
    mutable std::atomic<uint64_t> stat_get_device_ns_{0};
    mutable std::atomic<uint64_t> stat_get_device_ops_{0};
    mutable std::atomic<uint64_t> stat_scan_page_reads_{0};
    mutable std::atomic<uint64_t> stat_fallback_passes_{0};
    // Wasted-probe attribution (see the accounting in Get). Three causes, three fixes:
    //   fp      -- fingerprint false positive; the run exists and lacks the key. This is
    //              the only one the collision model n/2^K predicts.
    //   stale   -- the route outlived its run (page read failed); sweep latency.
    //   reprobe -- a re-probe charged by the transition retry ladder; commit races.
    mutable std::atomic<uint64_t> stat_probe_fp_{0};
    mutable std::atomic<uint64_t> stat_probe_stale_{0};
    mutable std::atomic<uint64_t> stat_probe_reprobe_{0};
    // Reads that returned not-found with ZERO TRLMap candidates but whose
    // immediate re-ask of the map DID return candidates: proof of transient
    // route invisibility, the one miss class the retry ladder cannot see
    // (it fires only on saw_skip/had_unresolved).
    mutable std::atomic<uint64_t> stat_zero_cand_reappear_{0};
    // fp by tier of the probed run (index clamped; see ReadStats::probe_fp_tier).
    mutable std::array<std::atomic<uint64_t>, 16> stat_probe_fp_tier_{};
    // Scan I/O: one contiguous multi-page read per request, all requests of a
    // wave issued together (UringRead::PreadBatch). Metadata owns every file
    // through completion; charges each to the IoScheduler as kGetRead, and records
    // verified-prefix byte counts. Corrupt bytes never enter a slab's readable
    // extent or the cache. Record-start validity remains the decoder's bitmap
    // decision. A corrupt speculative suffix does not invalidate its prefix.
    struct ScanPageRead {
        const BucketMetadata* metadata = nullptr;
        size_t first_page = 0;
        size_t pages = 0;
        uint8_t* buf = nullptr;
        ssize_t result = -1;
        bool corrupt = false; // First page after a positive result is corrupt.
    };
    // Optional independent CPU preparation overlaps the first submitted read
    // group. Exceptions are deferred until requests drain and fd pins release.
    void ReadScanPages(ScanPageRead* reads, size_t n,
                       void (*prepare)(void*) = nullptr, void* context = nullptr);
    // Scan-path counters (see ScanStats).
    mutable std::atomic<uint64_t> scan_stat_waves_{0};
    mutable std::atomic<uint64_t> scan_stat_cache_pages_{0};
    mutable std::atomic<uint64_t> scan_stat_pages_decoded_{0};
    mutable std::atomic<uint64_t> scan_stat_scans_{0};
    mutable std::atomic<uint64_t> scan_stat_completed_{0};
    mutable std::atomic<uint64_t> scan_stat_completed_runs_{0};
    mutable std::atomic<uint64_t> scan_stat_items_{0};
    mutable std::atomic<uint64_t> scan_stat_memtable_items_{0};
    mutable std::atomic<uint64_t> scan_stat_disk_items_{0};
    mutable std::atomic<uint64_t> scan_stat_runs_{0};
    mutable std::atomic<uint64_t> scan_stat_runs_deferred_{0};
    mutable std::atomic<uint64_t> scan_stat_runs_resumed_{0};
    mutable std::atomic<uint64_t> scan_stat_pages_{0};
    mutable std::atomic<uint64_t> scan_stat_page_bytes_{0};
    mutable std::atomic<uint64_t> scan_stat_device_bytes_{0};
    mutable std::atomic<uint64_t> scan_stat_device_ns_{0};
    mutable std::atomic<uint64_t> scan_stat_device_ops_{0};
    mutable std::atomic<uint64_t> scan_stat_memtable_cursors_{0};
    // Memtable cursor sources (diagnostic): the active set's index runs and
    // tails; sealed sets' merged views, and their per-shard runs and tails
    // when no merged view was available.
    mutable std::atomic<uint64_t> scan_stat_mem_active_runs_{0};
    mutable std::atomic<uint64_t> scan_stat_mem_active_tails_{0};
    mutable std::atomic<uint64_t> scan_stat_mem_sealed_merged_{0};
    mutable std::atomic<uint64_t> scan_stat_mem_sealed_runs_{0};
    mutable std::atomic<uint64_t> scan_stat_mem_sealed_tails_{0};
    mutable std::atomic<uint64_t> scan_stat_mem_sets_{0};
    mutable std::atomic<uint64_t> scan_stat_tail_records_{0};
    mutable std::atomic<uint64_t> scan_stat_tail_candidates_{0};
    mutable std::atomic<uint64_t> scan_stat_index_builds_{0};
    mutable std::atomic<uint64_t> scan_stat_errors_{0};

    // Put-path stall attribution (see WriteStallDiagString). A site is timed
    // ONLY when it actually blocks — try_lock failure, pressure >= 100, or the
    // rotation branch being taken — so an uncontended Put pays nothing, not
    // even a clock read. That matters: at ~1M puts/s an unconditional pair of
    // steady_clock::now() calls per site would itself be ~8% of a 1.15us Put.
    // Per-window BLOCKED-TIME accounting for the write path. The emit() figures
    // are cumulative max/count/avg, which cannot say how much of a COLLAPSE
    // window is spent where -- and the collapse windows are the whole question:
    // writes fall ~6x while CPU drops to 2.25 of 8 cores and lock traffic is
    // quiet. Differencing total_ns per window turns these into "thread-seconds
    // blocked per wall-second", which is directly comparable to the 8 writer
    // threads actually available.
public:
    struct StallTotals {
        uint64_t bp_ns = 0, set_ns = 0, rot_ns = 0, wal_ns = 0,
                 immut_ns = 0, flushgate_ns = 0, flushid_ns = 0;
        uint64_t bp_n = 0, set_n = 0, rot_n = 0, wal_n = 0,
                 immut_n = 0, flushgate_n = 0, flushid_n = 0;
        uint64_t bp_queue_n = 0, bp_tier_n = 0;
        uint64_t rot_lock_ns = 0, rot_walpath_ns = 0,
                 rot_qpush_ns = 0, rot_bytes_ns = 0,
                 rot_slab_ns = 0, rot_alloc_ns = 0,
                 rot_walrot_ns = 0;
    };

    struct WalDrainTotals {
        uint64_t rotations = 0, retired = 0, rotate_ns = 0, barrier_publish_ns = 0,
                 retire_ns = 0, retire_max_depth = 0;
    };
    WalDrainTotals GetWalDrainTotals() const {
        return {wal_rotations_.load(), wal_retired_.load(), wal_rotate_ns_.load(),
                wal_barrier_publish_ns_.load(), wal_retire_ns_.load(), wal_retire_max_depth_.load()};
    }
    struct WalSyncTotals {
        uint64_t requests = 0;
        uint64_t completions = 0;
        uint64_t busy_skips = 0;
        uint64_t errors = 0;
        bool busy = false;
    };
    WalSyncTotals GetWalSyncTotals() const {
        WalSyncTotals out;
        out.requests = wal_sync_requests_.load(std::memory_order_relaxed);
        out.completions = wal_sync_completions_.load(std::memory_order_relaxed);
        out.busy_skips = wal_sync_busy_skips_.load(std::memory_order_relaxed);
        out.errors = wal_sync_errors_.load(std::memory_order_relaxed);
        out.busy = wal_sync_busy_.load(std::memory_order_relaxed);
        return out;
    }
    StallTotals GetStallTotals() const {
        StallTotals out;
        const auto bp = write_pacer_.Snapshot();
        out.bp_ns = bp.total_ns;
        out.set_ns = stall_setmutex_.total_ns.load(std::memory_order_relaxed);
        out.rot_ns = stall_rotation_.total_ns.load(std::memory_order_relaxed);
        out.wal_ns = stall_walring_.total_ns.load(std::memory_order_relaxed);
        out.immut_ns = stall_immutslot_.total_ns.load(std::memory_order_relaxed);
        out.flushgate_ns = stall_flushgate_.total_ns.load(std::memory_order_relaxed);
        out.flushid_ns = stall_flushid_.total_ns.load(std::memory_order_relaxed);
        out.bp_n = bp.count;
        out.set_n = stall_setmutex_.count.load(std::memory_order_relaxed);
        out.rot_n = stall_rotation_.count.load(std::memory_order_relaxed);
        out.wal_n = stall_walring_.count.load(std::memory_order_relaxed);
        out.immut_n = stall_immutslot_.count.load(std::memory_order_relaxed);
        out.flushgate_n = stall_flushgate_.count.load(std::memory_order_relaxed);
        out.flushid_n = stall_flushid_.count.load(std::memory_order_relaxed);
        out.bp_queue_n = bp.queue;
        out.bp_tier_n = bp.tier;
        out.rot_lock_ns = rot_steps_[kRotLock].total_ns.load(std::memory_order_relaxed);
        out.rot_walpath_ns = rot_steps_[kRotWalPath].total_ns.load(std::memory_order_relaxed);
        out.rot_qpush_ns = rot_steps_[kRotQPush].total_ns.load(std::memory_order_relaxed);
        out.rot_bytes_ns = rot_steps_[kRotBytes].total_ns.load(std::memory_order_relaxed);
        out.rot_slab_ns = rot_steps_[kRotSlab].total_ns.load(std::memory_order_relaxed);
        out.rot_alloc_ns = rot_steps_[kRotAlloc].total_ns.load(std::memory_order_relaxed);
        out.rot_walrot_ns = rot_steps_[kRotWalRotate].total_ns.load(std::memory_order_relaxed);
        return out;
    }

private:
    struct StallSite {
        std::atomic<uint64_t> max_ns{0};
        std::atomic<uint64_t> total_ns{0};
        std::atomic<uint64_t> count{0};
        // 3-4 shared-cache-line RMWs per call. get_segs_ fires four of these per
        // Get, so this is compiled out entirely under -DAXIOM_INSTRUMENT=0.
        void Record(uint64_t ns) {
#if AXIOM_INSTRUMENT
            total_ns.fetch_add(ns, std::memory_order_relaxed);
            count.fetch_add(1, std::memory_order_relaxed);
            uint64_t prev = max_ns.load(std::memory_order_relaxed);
            while (ns > prev &&
                   !max_ns.compare_exchange_weak(prev, ns, std::memory_order_relaxed)) {}
#else
            (void)ns;
#endif
        }
    };
    // READ-PATH SEGMENTS. Reads cost 96us with no writers and 110-240us under
    // write load, while the device serves in ~80us, CPU sits at 20% and
    // runqueue wait is negligible -- so ~75us/read is unattributed. These four
    // sites sum to the whole Get, turning that residual into a line item.
    // get_resolve: TRLMap candidates + bucket_metadata_mutex_ + metadata copy
    // get_open   : fd-cache pin (shard mutex) + fence/separator lookup
    // get_pread  : the read syscall itself (device + kernel)
    // get_total  : end-to-end Get
    // kGetMem CLOSES THE BLIND SPOT THAT MADE THE OTHERS UNREADABLE. kGetTotal was
    // timed from t_res0 -- i.e. from TRLMap resolution onward -- so the memtable
    // probe prefix was never measured, and Gets satisfied FROM a memtable returned
    // early without recording anything at all. That made the segments mutually
    // inconsistent with the harness: a churn window reported 166.0us per reader Get
    // while gseg reported tot=44.2us, and the reader subset alone accounted for
    // 80.1 of the 80 available thread-seconds. The prefix is where the difference
    // lives, and it is the expensive part: every Get probes every memtable of every
    // live set under a shared lock, measured at ~30 lock acquisitions per Get. The
    // same 8 threads do 92.7k Gets/s on a QUIESCED db (matching fio's 92.1k IOPS)
    // and 48.3k during churn with no compaction reads at all, so the loss is
    // contention with inserts, not device and not our disk path.
    // kGetMem is appended, NOT inserted, so existing indices 0-3 keep their meaning.
    // kGetFqmx / kGetProbe SPLIT kGetMem, which lumps two unrelated waits and so
    // cannot say which to fix. Measured: the prefix costs ~24us per MILLION puts/s
    // (linear, ten windows, two runs), tracks mtlock exactly, and is NOT the absl
    // rehash -- pre-sizing the table (AXIOM_MT_RESERVE=1) left the mean flat
    // (47.1 -> 50.1us at matched write rate) and made the MAX worse
    // (105,534 -> 153,811us). So something holds a lock for ~150ms and it is not
    // table growth. The two candidates inside the prefix:
    //   kGetFqmx  the brief flush_queue_mutex_ / active_set registration -- a PLAIN
    //             exclusive std::mutex with 16 holders including the flush workers.
    //             Held only to snapshot the set list, so it should be cheap; if it
    //             is not, someone else is holding it long.
    //   kGetProbe the ~30 per-shard rw_lock_ probes. Collision model: at 2M puts/s
    //             a shard's lock is held ~3.75% of the time, so 30 probes give ~68%
    //             chance of one contended acquisition, each a futex round-trip.
    // The tension this settles: the negative filter cut shared acquisitions 10.9x
    // and bought only 25% of latency, which the probe model cannot explain.
    enum GetSeg { kGetResolve = 0, kGetOpen, kGetPread, kGetTotal, kGetMem,
                  kGetFqmx, kGetProbe, kGetSegCount };
    mutable StallSite get_segs_[kGetSegCount];
public:
    struct GetSegStats { uint64_t count, total_ns, max_ns; };
    // Number of segments GetSegment() exposes. PUBLIC because callers size arrays
    // from it: main.cpp's per-window differencing had them as a literal [4] while
    // its loop iterated 5 after kGetMem was appended, so index 4 read AND WROTE one
    // past the end -- a stack overrun that underflowed the count to
    // 18446744045315002684 and progressively corrupted the neighbouring deltas
    // (res read 48.2us and 264.1us against a true 1-2us). A static_assert against
    // this constant makes that drift a compile error instead of plausible numbers.
    static constexpr int kGetSegPublicCount = kGetSegCount;
    static_assert(kGetSegPublicCount == 7,
                  "GetSeg grew: update callers that size arrays from this");
    GetSegStats GetSegment(int i) const {
        return {get_segs_[i].count.load(std::memory_order_relaxed),
                get_segs_[i].total_ns.load(std::memory_order_relaxed),
                get_segs_[i].max_ns.load(std::memory_order_relaxed)};
    }
private:
    // UNMEASURED WAITS, now closed. bp/setmx/rot covered admission control, the
    // global set mutex and rotation -- but a Put can also block in
    // WalRingEnqueue (ring full: 512 PAUSEs then repeated 20us sleeps, entirely
    // uninstrumented) and on the memtable's own exclusive lock (its contention
    // RATE was counted, never its TIME). With setmx now ~0 after c1ba5eb, these
    // are the remaining candidates for why ingest cannot fill the device's write
    // capacity in merge-free windows.
    mutable StallSite stall_walring_;       // ring full -> drainer is behind
    mutable StallSite stall_setmutex_;      // waiting to acquire active_set_mutex_
    mutable StallSite stall_rotation_;      // the rotation critical section itself
    mutable StallSite stall_immutslot_;     // rotation waiting for an immutable slot
    // FLUSH-SIDE waits. Why flu-wr sits at qd 0.2-0.8 with 8 flush threads
    // configured: both waits below are taken AFTER the set is popped off
    // flush_queue_, and every flush thread blocks on the SAME condition, so
    // flush's device concurrency is a switch (8 or 0), not a gradient -- which
    // is burstiness by construction rather than by pacing policy. Neither wait
    // was attributed, so "flush is slow" and "flush is parked" were
    // indistinguishable. Timed with the now() the gripe timers already take.
    mutable StallSite stall_flushgate_;     // tier-0 invariant gate (TierHasRoomFor(0))
    mutable StallSite stall_flushid_;       // AllocateForL0 retry loop (id exhaustion)
    // WHICH admission term paces the writers. bp proves writers are throttled,
    // but the window line's tiers=[...] is an instant sampled at print time
    // while bp accumulates over the whole window, so an empty tier snapshot
    // does not clear the tier term -- neither candidate is falsifiable from the
    // window line alone. Counted only where pressure >= 100, a path that
    // already sleeps.
    // Rotation step breakdown, so the residual after a fix is attributable
    // without another instrumentation round. Timed unconditionally: rotation
    // fires ~once per memtable set (144 times in a 60M-op churn), not per Put.
    enum RotStep { kRotLock = 0, kRotWalPath, kRotQPush, kRotBytes,
                   kRotSlab, kRotAlloc, kRotWalRotate, kRotStepCount };
    mutable StallSite rot_steps_[kRotStepCount];

    // True when the TRLMap provably indexes every persisted key (tiered mode,
    // no pre-existing runs at construction). Gates TRLMap-routed reads.
    bool trlmap_authoritative_ = false;
    
    // Internal methods
    // Publish/retire a run's metadata. Caller MUST already hold
    // bucket_metadata_mutex_ EXCLUSIVELY; both keep disk_pages_total_ in
    // lockstep with the map, so every mutation path must go through them.
    void PublishBucketMetadataLocked(const std::string& bucket_id, BucketMetadata md);
    void PublishBucketMetadataLocked(uint16_t bucket_num, BucketMetadata md);
    void PublishBucketMetadataLocked(
        uint16_t bucket_num, std::shared_ptr<BucketMetadata> md);
    void PublishCompactionSealLocked(
        BucketMetadata seal_meta,
        const std::vector<uint16_t>& input_buckets, bool combined_bottom);
    void ClearCompactionScanCoverageLocked(uint16_t output_bucket);
    // A retired run's cached fds and pages. Retirement removes the run from
    // the published map under the resolver locks; closing its fds and
    // dropping its page-cache incarnation needs neither lock.
    struct RetiredRunCaches {
        uint64_t bucket_number = 0;
        uint64_t incarnation = 0;
    };
    // With `deferred`, the cache drops are appended there for the caller to
    // run after releasing the locks; without it they run inline.
    void RetireBucketMetadataLocked(const std::string& bucket_id,
                                    std::vector<RetiredRunCaches>* deferred = nullptr);
    void RetireBucketMetadataLocked(uint16_t bucket_num,
                                    std::vector<RetiredRunCaches>* deferred = nullptr);
    void DropRetiredRunCaches(const RetiredRunCaches& run);
    void EnsureActiveMemtableSet();
    MemtableSet* AllocateMemtableSet(size_t set_bytes, size_t shard_count);
    void ActivateMemtableSet(MemtableSet* set, const MemtableSet* reuse_empty = nullptr);
    MemtableSet* NewMemtableSet(size_t set_bytes, size_t shard_count);
    MemtableSet* AcquirePreparedMemtableSet(size_t set_bytes,
                                            size_t shard_count, bool no_wait = false,
                                            bool cancellable = false);
    MemtableSet* TakePreparedMemtableSet(size_t set_bytes, size_t shard_count,
                                        bool no_wait = false, bool cancellable = false);
    void MemtablePrepareThreadMain();
    void StartMemtablePrepareThread();
    void StopMemtablePrepareThread();
    size_t SuccessorMemtableShardCount(const MemtableSet* completed_set);
    void TriggerFlushIfNeeded();
    void FlushWorkerThread();
    void FlushMemtableSets(
        std::vector<std::pair<MemtableSet*, std::string>> flush_batch);
    uint64_t BeginFlushService();
    void FinishFlushService(uint64_t token, uint64_t successful_retired_bytes);
    void AccountImmutableMemtableSet();
    void WaitForImmutableMemtableSlot(bool cancellable = false);
    void ObserveL0LogicalRuns();
    void CompactionWorkerThread();
    // Scan tiers for one qualifying merge and run it. Returns true if a merge ran.
    bool TryCompactOneTier(int manual_tier = -1, bool rewrite_cohort = false);
    void ForceFlushImpl(bool close_generation, uint64_t* closed_before,
                        bool terminal = false);
    void MaybeCloseSealedL0Generation(uint64_t generation);
    void MaybeCloseSealedL0Predecessors();
    Status WaitForPreIngestFlushes(uint64_t generation);
    void NotifyShutdownIoFailure();
    void RetireTerminalRouting();
    // Verify that the structural boundary already established the requested
    // output tier before a merge is allowed to allocate into it.
    bool EnsureTierExists(uint32_t tier);
    void InitializeRollingTierLayout();
    bool AppendRollingBottom(uint64_t expected_geometry_epoch);
    bool DeepenBeforeBottom(uint64_t expected_geometry_epoch);
    void RegradeEmptiedTier(uint32_t tier);
    std::error_code PersistTierLayout(uint32_t active_graded_tiers) const;
    void CreateNewWAL();
    void LoadWALMetadata();
    void UpdateWALMetadata(const std::string& wal_file_path, uint64_t first_seq, uint64_t last_seq);
    void LoadBucketMetadata();

    struct BottomTransition {
        bool active = false;
        bool output_complete = false;
        uint16_t route_value = 0;
        std::optional<uint16_t> old_bucket;
        uint16_t new_bucket = 0;
        BucketMetadataRanges ranges;
    } bottom_transition_;
    // Metadata-lock protected, one entry per active selected-value fold.
    // Disjoint tiers must not overwrite a single global transition. Size is
    // bounded by claimed compactions, never by keys or physical entries.
    absl::flat_hash_map<uint16_t, BottomTransition> young_transitions_;
    // Logical value -> complete physical generation, guarded by metadata
    // mutex. Run-sized only; scans continue to lease physical metadata images.
    absl::flat_hash_map<uint16_t, uint16_t> run_generation_bindings_;
    uint16_t bottom_route_value_ = 0;
    std::optional<uint16_t> bottom_resident_bucket_;

    // Pending status is part of read publication, not a per-key lookup of
    // compaction scheduler state. Updated under the metadata writer guard
    // before a producer exposes routes and before its memory owner disappears.
    std::set<uint16_t> read_pending_flush_, read_pending_merge_;
    struct PublishedReadMetadata {
        decltype(bucket_metadata_) buckets;
        decltype(range_tombstone_runs_) ranges;
        decltype(bucket_route_redirects_) redirects;
        decltype(bucket_route_range_redirects_) range_redirects;
        decltype(bucket_scan_range_redirects_) scan_redirects;
        decltype(young_transitions_) young;
        decltype(run_generation_bindings_) bindings;
        BottomTransition bottom;
        std::optional<uint16_t> resident;
        std::set<uint16_t> pending_flush, pending_merge;
    };
    using ReadMetadataDomain = HazardSnapshot<PublishedReadMetadata>;
    ReadMetadataDomain read_metadata_;
    class MetadataWriteGuard {
    public:
        explicit MetadataWriteGuard(Database& db);
        ~MetadataWriteGuard() noexcept(false);
        MetadataWriteGuard(const MetadataWriteGuard&) = delete;
        MetadataWriteGuard& operator=(const MetadataWriteGuard&) = delete;
    private:
        Database& db_;
        int exceptions_;
        ReadMetadataDomain::Retired retired_;
        std::unique_lock<std::shared_mutex> lock_;
    };
    ReadMetadataDomain::Retired PublishReadMetadataLocked();

    // Helper function to read a page from a bucket by page index
    // Computes SSTable path and page offset automatically from metadata
    // aligned_buffer must be a pre-allocated 4096-byte aligned buffer
    // Caller must already have metadata locked
    bool ReadBucketPage(const BucketMetadata& metadata, size_t page_index,
                        void* aligned_buffer, ssize_t* bytes_read_out,
                        bool check_valid = true, std::error_code* error = nullptr);
};

} // namespace axiom

#endif // DATABASE_H
