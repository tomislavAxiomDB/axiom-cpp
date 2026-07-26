#ifndef DATABASE_H
#define DATABASE_H

#include <cstdint>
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
#include "memtable.h"
#include "flush.h"
#include "wal.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "trl_map.h"
#include <map>
#include <set>
#include <unordered_map>
#include <filesystem>
#include <iostream>
#include <condition_variable>
#include "absl/container/btree_map.h"

namespace axiom {

// Configuration options for the database
struct DatabaseConfig {
    // Number of memtables per MemtableSet. Each is its own shared_mutex + arena + map,
    // and SelectMemtable() pins every writer thread to a sticky home shard, so this is
    // the WRITE CONCURRENCY knob: a shard shared by k writers serialises those k writers
    // on one exclusive rwlock.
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
    
    // Maximum size per memtable (default: 64 MiB)
    size_t max_memtable_size = 64 * 1024 * 1024;

    // Write backpressure (RocksDB-style slowdown/stop), bounding the flush
    // backlog so a write burst can never queue unbounded memtable memory
    // (measured failure: a 100M load outran flush and silently held ~22 GB).
    // Backlog is counted in queued MemtableSets (each up to
    // num_memtables * max_memtable_size bytes).
    //   - At >= slowdown sets: each Put is paced to delayed_write_bytes_per_sec.
    //   - At >= stop sets: Put blocks until the flush workers drain below.
    // 0 disables the respective trigger.
    size_t flush_backlog_slowdown_sets = 2;
    size_t flush_backlog_stop_sets = 4;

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
    // Expressed as a multiple of each tier's own merge trigger (k_l0 for tier 0,
    // k_general below), so it scales with fanout instead of being an absolute run count:
    //   >= slowdown_mult * trigger : pace writes through the existing token bucket
    //   >= stop_mult     * trigger : block until compaction pulls the tier back down
    // 0 disables either gate. With this on, the churn rate IS the sustainable rate and
    // the drain is near-empty by construction.
    size_t tier_runs_slowdown_mult = 2;
    size_t tier_runs_stop_mult = 4;
    size_t delayed_write_bytes_per_sec = 32u * 1024 * 1024;

    // Skip the WAL entirely (durability = flush only). For benchmarking the
    // write path's scaling without WAL serialization; also legitimate for
    // bulk loads that re-run on failure.
    bool disable_wal = false;
    
    // Number of pages to accumulate before flushing buffer (default: 16)
    // Must be a power of 2, divisible by 8, and divide evenly into 16384
    size_t pages_before_flush = 16;
    
    // Number of valid pages per chunk for fence pointer indexing (default: 1024)
    size_t chunk_num_pages = 1024;
    
    // Zstd compression level for chunk separators (default: 3, range: 1-22)
    int zstd_compression_level = 3;
    
    // Base directory for storing data files
    std::string data_directory = "./data";
    
    // Number of background flush threads
    size_t num_flush_threads = 1;
    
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
    int merge_partitions = 1;
    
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
    // compaction scheduling). When true: L0 flushes fill tier 0; when tier t holds >= K_t
    // complete runs (K_0 = k_l0, else k_general), the K_t oldest are sort-merged into one run
    // in tier t+1 — always the next tier. The tier count is not fixed: when a merge promotes
    // past the deepest tier, a new tier is created on demand (allocator ID range appended +
    // TRLMap level appended), so levels grow with data volume like a proper size-tiered LSM.
    // Each tier owns a contiguous bucket-ID range of 2*K_t IDs, which is also its TRLMap
    // level's value routing range — tier membership is implicit in the bucket ID. Every
    // tier's TRLMap level starts at the same bit_space_power/lookahead_bits; load-driven
    // widening sizes each level at runtime.
    bool size_tiered = false;
    uint32_t k_l0 = 16;       // runs in tier 0 that trigger a merge
    uint32_t k_general = 8;   // runs in tier i>0 that trigger a merge
    // Compaction worker poll interval when idle (ms).
    size_t compaction_poll_ms = 50;
    // Periodic malloc_trim(0) interval in ms; 0 disables (default).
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
    size_t malloc_trim_interval_ms = 0;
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
    // K-governor target fill (docs/trlmap_k_governor.md). When > 0, the level
    // worker ignores the widen/narrow thresholds and drives each level's bsp to
    // round(log2(N_i / this)), i.e. target fill = this (~0.69 = ln2 optimum).
    // 0 = legacy threshold mode.
    double trlmap_governor_fill_target = 0.0;
    // Governor target FPR (docs/trlmap_k_governor.md). When > 0 (with a fill
    // target set), the governor maintains K = ceil(log2(N_total/this)) and solves
    // the per-level bsp/la split for memory. 0 = fill targeting only.
    double trlmap_governor_fpr = 0.0;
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
    
    // Put a key-value pair into the database
    // Returns error code on failure
    std::error_code Put(const uint8_t* key, size_t key_len,
                       const uint8_t* value, size_t value_len);
    
    // Get a value by key
    // Returns true if found, false otherwise
    // Sets error code on failure
    bool Get(const uint8_t* key, size_t key_len,
             std::vector<uint8_t>& value_out,
             std::error_code& error);
    
    // Get configuration
    const DatabaseConfig& GetConfig() const { return config_; }
    
    // Get number of active memtables
    size_t GetActiveMemtableCount() const;
    
    // Get number of MemtableSets in flush queue
    size_t GetFlushQueueSize() const;
    
    // Force flush of all memtables to SSTables (blocks until complete)
    // Useful for testing and ensuring data is persisted to disk
    void ForceFlush();
    
    // Shutdown database gracefully (wait for all flushes to complete)
    void Shutdown();
    
    // Print bucket metadata summary statistics
    void PrintBucketStats() const;
    
    // Get TRLMap pointer for tests (key-to-bucket mapping). May be null.
    TRLMap* GetTRLMap() { return trl_map_.get(); }
    const TRLMap* GetTRLMap() const { return trl_map_.get(); }

    // Get bucket ID allocator (for compaction: allocate/reuse output id, register compacted run).
    BucketIdAllocator* GetBucketIdAllocator() { return bucket_id_allocator_.get(); }
    const BucketIdAllocator* GetBucketIdAllocator() const { return bucket_id_allocator_.get(); }
    
    // In-memory fence/metadata footprint, aggregated across live buckets.
    struct FenceMemory {
        uint64_t compressed_chunk_seps = 0;  // zstd blocks (intra-chunk separators)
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
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        for (const auto& [id, md] : bucket_metadata_) {
            fm.buckets++;
            fm.fence_pointers_raw += md.fence_pointers_raw.size();
            fm.valid_bitmaps += md.valid_pages_bitmap.size();
            fm.sstable_ids += md.sstable_ids.size() * sizeof(uint64_t);
            for (const auto& c : md.chunks) {
                fm.compressed_chunk_seps += c.compressed_data.size();
                fm.chunk_structs += sizeof(c);
            }
            for (const auto& sep : md.chunk_separators) fm.inter_chunk_seps += sep.size();
        }
        fm.total = fm.compressed_chunk_seps + fm.inter_chunk_seps + fm.fence_pointers_raw +
                   fm.valid_bitmaps + fm.sstable_ids + fm.chunk_structs;
        return fm;
    }

    // Read-path counters (relaxed atomics, negligible cost): decompose Gets
    // into bucket probes, wasted probes (scan found nothing — false-positive
    // candidates or stale ordering), and physical page reads.
    struct ReadStats {
        uint64_t gets;
        uint64_t bucket_probes;
        uint64_t probe_misses;
        uint64_t page_reads;
        uint64_t fallback_passes;  // second probe attempts (skip/unresolved triggers)
    };
    ReadStats GetReadStats() const {
        return {stat_gets_.load(std::memory_order_relaxed),
                stat_bucket_probes_.load(std::memory_order_relaxed),
                stat_probe_misses_.load(std::memory_order_relaxed),
                stat_page_reads_.load(std::memory_order_relaxed),
                stat_fallback_passes_.load(std::memory_order_relaxed)};
    }

    // Get bucket IDs sorted by recency (newest first)
    // Returns vector of bucket_id strings, ordered from most recent to oldest
    std::vector<std::string> GetBucketsByRecency() const;

    // Debug: candidate page for a key per the LIVE in-memory metadata of a bucket
    // (what Get actually consults). SIZE_MAX if bucket unknown / no candidate.
    size_t DebugCandidatePage(const std::string& bucket_id, const std::vector<uint8_t>& key) const {
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        auto it = bucket_metadata_.find(bucket_id);
        if (it == bucket_metadata_.end()) return SIZE_MAX;
        return it->second.find_candidate_page(key);
    }

    // True when no tier currently qualifies for a merge and no merge is in flight.
    // (Tiered mode; always true when num_tiers == 1.)
    bool CompactionQuiescent() const;
    // Adaptive L0 set budget (author design, 2026-07-23): total memtable-set
    // bytes = clamp(configured floor, sqrt(on-disk bytes * 2MB), 512MB).
    // Run-creation rate scales as 1/sqrt(N) while ID lifetimes grow with N,
    // keeping the concurrent bucket-ID footprint bounded WITHOUT widening
    // TRLMap value ranges. Ceiling is a bounded constant per the memory
    // doctrine (reached past ~130GB on disk).
    size_t AdaptiveSetBytes() const;

    // ─── Write admission control ────────────────────────────────────────────────
    // ONE gate, not one per downstream stage. The write pipeline moves at the speed of
    // its slowest stage, so admitting writes against the fastest one is precisely what
    // manufactures deferred debt: bounding only the flush queue let writers outrun
    // compaction to 17 runs against a trigger of 4, and that debt reappeared later as a
    // multi-minute drain rather than as backpressure at the time it was incurred.
    //
    // WritePressurePct normalises every stage onto one scale so they can be compared:
    //   100 == that stage's slowdown threshold, 200 == its stop threshold.
    // Both stages happen to place stop at 2x slowdown (flush 4/2 sets, compaction 4/2
    // trigger-multiples), so a single pair of thresholds governs all of them and adding a
    // future stage means adding one term here, not another gate in Put.
    uint32_t WritePressurePct() const;
    void ApplyWriteBackpressure(size_t write_bytes);
    // Forensics for drain instrumentation: why is CompactionQuiescent false?
    // "inflight=N tiers=[t0:runs/k ...]" — tiers at/over their k are the busy
    // trigger; inflight>0 with all tiers under k means a merge is executing
    // (or a leaked counter).
    std::string CompactionStateString() const;

private:
    // Configuration
    DatabaseConfig config_;
    
    // Active MemtableSet (for writes)
    MemtableSet* active_memtable_set_;
    mutable std::mutex active_set_mutex_;
    
    // Queue of MemtableSets awaiting flush, paired with their WAL file paths.
    // A deque so Get can iterate it (newest-first) — keys in rotated-but-unflushed
    // sets must stay readable.
    std::deque<std::pair<MemtableSet*, std::string>> flush_queue_;
    // Sets popped by a flush worker and currently being written. Registered under
    // flush_queue_mutex_; unregistered (same mutex) after the run's metadata is
    // published and before deletion, so Get never sees a window where a key is
    // neither in memory nor on disk.
    std::vector<MemtableSet*> flushing_sets_;
    mutable std::mutex flush_queue_mutex_;
    // Write backpressure: lock-free mirror of flush_queue_.size() so Put's
    // fast path never touches flush_queue_mutex_; cv wakes stop-stalled
    // writers when a flush worker pops (and on shutdown).
    std::atomic<size_t> flush_queue_len_{0};
    std::condition_variable flush_backlog_cv_;
    // Compaction backlog signal for run-count backpressure: max over tiers of
    // (complete runs * 100 / that tier's merge trigger). 100 == exactly at trigger.
    // Published by TryCompactOneTier, which already walks every tier computing both
    // numbers on each poll, so maintaining this costs nothing. The Put fast path reads
    // one relaxed atomic -- it must NOT call GetCompleteRunsInTier, which allocates a
    // vector per tier. Staleness is bounded by compaction_poll_ms, which is fine for
    // backpressure, and stop-waiters use a timed wait so a missed notify degrades to a
    // re-check instead of a hang.
    std::atomic<uint32_t> tier_runs_pct_{0};
    // Slowdown pacing clock (ns since steady_clock epoch): each paced write
    // reserves its slot via fetch_add(cost) — multi-writer-correct token
    // bucket with no lock and no per-thread state.
    std::atomic<uint64_t> write_pace_ns_{0};
    // OBSERVED flush drain rate (bytes/sec, EWMA). Write pacing exists to match
    // admission to the rate flush can retire, so it must be DERIVED from that
    // rate -- not frozen at a constant chosen for an assumed device. Measured:
    // off-cpu profiling put 40% of all voluntary context switches inside
    // Database::Put, i.e. in the pacing sleep itself, while the hardcoded
    // delayed_write_bytes_per_sec of 32MB/s throttled a device sustaining ~300MB/s
    // of writes. config_.delayed_write_bytes_per_sec is now a FLOOR: the measured
    // rate can only lift it, so this cannot pace more aggressively than before.
    std::atomic<uint64_t> observed_flush_bps_{0};
    
    // Background flush threads
    std::vector<std::thread> flush_threads_;
    std::atomic<bool> shutdown_flag_;

    // Background size-tiered compaction threads (num_compaction_threads, tiered mode only)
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
    std::unordered_map<uint16_t, std::vector<uint16_t>> pending_merge_inputs_;
    // Pending FLUSH buckets (guarded by compacting_mutex_): routes are
    // inserted while the run is written, metadata publishes moments later.
    // Every key in that window is memtable-resident (active/queued/flushing
    // sets are searched before any bucket probe), so a candidate pointing at
    // a pending flush bucket carries nothing a reader needs — resolution
    // SKIPS it at memory cost instead of treating it as a transition.
    std::set<uint16_t> pending_flush_buckets_;
    // Transient-ENOSPC backoff counter (host backend refusals with fs space
    // available; see the FATAL handler). Reset on any successful merge.
    std::atomic<uint32_t> enospc_retries_{0};
    std::mutex compacting_mutex_;
    // In-flight merges (for quiescence checks in tests/shutdown)
    std::atomic<size_t> in_flight_compactions_{0};
    // Serializes on-demand tier creation (TRLMap AddLevel + allocator AddTier must
    // appear atomic to other workers).
    std::mutex tier_grow_mutex_;
    
    // Counter for in-flight flushes (incremented when popping from queue, decremented when flush completes)
    std::atomic<size_t> in_flight_flushes_;
    std::condition_variable flush_complete_cv_;
    mutable std::mutex flush_complete_mutex_;
    
    // Bucket ID allocator: bounded pool, marker-based recency, next-seq for L0
    std::unique_ptr<BucketIdAllocator> bucket_id_allocator_;

    // WAL for durability (one per active memtable set)
    std::unique_ptr<WAL> wal_;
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
    std::unique_ptr<WalRingCell[]> wal_ring_;
    std::atomic<uint64_t> wal_ring_enq_{0};
    uint64_t wal_ring_deq_ = 0;      // drainer-only
    std::thread wal_drain_thread_;
    // Periodic malloc_trim worker (see malloc_trim_interval_ms).
    std::thread malloc_trim_thread_;
    void MallocTrimThreadMain();
    std::atomic<bool> wal_drain_stop_{false};
    void WalRingEnqueue(uint8_t kind, const uint8_t* key, size_t key_len,
                        const uint8_t* value, size_t value_len, uint64_t op_seq);
    void WalDrainThreadMain();
    // Rotation, async flavor: pre-generates the next WAL path (so callers pair
    // {set, old path} exactly as before), updates current_wal_file_path_, and
    // enqueues the ROTATE marker. Always a fresh path — the old "reuse empty
    // file" branch is unsound once file open/close is asynchronous (shared
    // inode with the flush worker's post-flush delete).
    void RotateWALAsync();
    mutable std::mutex wal_mutex_;
    
    // Global sequence number generator (atomic for thread safety)
    std::atomic<uint64_t> next_sequence_number_;
    
    // WAL ID counter for generating unique WAL file names
    std::atomic<uint64_t> next_wal_id_;
    
    // WAL file metadata: filename -> (first_seq, last_seq)
    // Loaded on startup, updated as WAL files are created/closed
    std::map<std::string, std::pair<uint64_t, uint64_t>> wal_metadata_;
    mutable std::mutex wal_metadata_mutex_;
    
    // Bucket metadata: bucket_id -> BucketMetadata
    // Loaded on startup, updated when new buckets are created
    std::map<std::string, BucketMetadata> bucket_metadata_;
    // shared_mutex: Get holds it SHARED across its whole bucket-probe section
    // (including disk reads), so concurrent readers scale; flush/compaction
    // metadata updates take it exclusive for microseconds.
    mutable std::shared_mutex bucket_metadata_mutex_;
    
    // TRLMap for key-to-bucket mapping (Temporally-Regenerative Lookahead map)
    // Default bitSpaceSize: 2^24 (16,777,216)
    std::unique_ptr<TRLMap> trl_map_;
    mutable std::atomic<uint64_t> stat_gets_{0};
    mutable std::atomic<uint64_t> stat_bucket_probes_{0};
    mutable std::atomic<uint64_t> stat_probe_misses_{0};
    mutable std::atomic<uint64_t> stat_page_reads_{0};
    mutable std::atomic<uint64_t> stat_fallback_passes_{0};

    // True when the TRLMap provably indexes every persisted key (tiered mode,
    // no pre-existing runs at construction). Gates TRLMap-routed reads.
    bool trlmap_authoritative_ = false;
    
    // Internal methods
    void EnsureActiveMemtableSet();
    void TriggerFlushIfNeeded();
    void FlushWorkerThread();
    void FlushMemtableSet(MemtableSet* memtable_set, const std::string& wal_file_path);
    void CompactionWorkerThread();
    // Scan tiers for one qualifying merge and run it. Returns true if a merge ran.
    bool TryCompactOneTier();
    // Ensure tier `tier` exists (TRLMap level routable, allocator range allocatable),
    // creating it if this merge is promoting past the deepest tier. Returns false on error.
    bool EnsureTierExists(uint32_t tier);
    void CreateNewWAL();
    void LoadWALMetadata();
    void UpdateWALMetadata(const std::string& wal_file_path, uint64_t first_seq, uint64_t last_seq);
    void LoadBucketMetadata();

    // Helper function to read a page from a bucket by page index
    // Computes SSTable path and page offset automatically from metadata
    // aligned_buffer must be a pre-allocated 4096-byte aligned buffer
    // Caller must already have metadata locked
    bool ReadBucketPage(const BucketMetadata& metadata, size_t page_index,
                        void* aligned_buffer, ssize_t* bytes_read_out,
                        bool check_valid = true);
};

} // namespace axiom

#endif // DATABASE_H

