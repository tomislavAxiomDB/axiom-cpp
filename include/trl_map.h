#ifndef TRL_MAP_H
#define TRL_MAP_H

#include "diagnostic.h"
#include <chrono>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <cstdlib>
#include <string>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <condition_variable>
#include <thread>
#include <vector>
#include <array>
#include <limits>
#include <optional>
#include <functional>

#include "rinne_rt.h"  // Rinne pool allocator C API for per-chunk entries buffers
#include "mmap_large_allocator.h"
#include "axiom/slice.h"
#include "absl/container/inlined_vector.h"

// Compile-time chunk granularity: 2^N slots per chunk (bitmap bits) and per lock region.
// Override at build time, e.g. -DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=11 for 2048 slots/chunk.
#ifndef AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2
#define AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 10
#endif

namespace axiom {

class CompactionRoutePipeline;
class IoRetryContext;

inline constexpr unsigned kTrlSlotsPerChunkLog2 =
    static_cast<unsigned>(AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2);
inline constexpr uint64_t kTrlSlotsPerChunk = 1ULL << kTrlSlotsPerChunkLog2;

// Hard cap on level count. The per-level packed-entry counters are touched
// lock-free by every insert/remove, so the array is allocated at this fixed
// capacity once and never reallocated; AddLevel grows only the active length.
// Size-tiered growth is logarithmic in data volume — 64 levels is beyond any
// reachable dataset.
inline constexpr size_t kTrlMaxLevels = 64;
inline constexpr size_t kTrlChunkBitmapBytes = static_cast<size_t>(kTrlSlotsPerChunk / 8ULL);

static_assert(kTrlSlotsPerChunkLog2 >= 3 && kTrlSlotsPerChunkLog2 <= 24,
              "AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 must be between 3 and 24");

inline constexpr uint64_t TrlSlotChunkIndex(uint64_t global_slot) {
    return global_slot >> kTrlSlotsPerChunkLog2;
}
inline constexpr uint64_t TrlSlotBitOffsetInChunk(uint64_t global_slot) {
    return global_slot & (kTrlSlotsPerChunk - 1ULL);
}

// Entries-buffer allocator switch: Rinne pool (default) or plain malloc
// (-DAXIOM_TRLMAP_MALLOC_ENTRIES=ON, allocator A/B benchmarking only). In
// malloc mode the "handle" is the raw pointer; pin/translate/release calls
// stay in place because the rinne runtime passes non-handle values (high bit
// clear) through untouched, so all TRLMap code is byte-identical across modes.
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
using TrlEntriesHandle = uint64_t;
inline TrlEntriesHandle TrlEntriesAlloc(size_t n) {
    return (uint64_t)(uintptr_t)std::malloc(n);
}
inline TrlEntriesHandle TrlEntriesRealloc(TrlEntriesHandle h, size_t n) {
    // Same contract as rinne_hrealloc: 0 on failure with the old block
    // intact; h==0 allocates fresh (realloc(NULL, n) == malloc(n)).
    return (uint64_t)(uintptr_t)std::realloc((void*)(uintptr_t)h, n);
}
inline void TrlEntriesFree(TrlEntriesHandle h) {
    std::free((void*)(uintptr_t)h);
}
inline uint64_t TrlEntriesRuntimeHandle(TrlEntriesHandle h) { return h; }
inline size_t TrlEntriesRequestBlockSize(size_t n) { return n; }
inline size_t TrlEntriesHandleSlotBytes() { return 0; }
inline size_t TrlEntriesBlockSize(TrlEntriesHandle, size_t requested) {
    return requested;
}
#else
// A Rinne runtime handle is [tag:1, id:31, byte-offset:32].  Chunk entry
// buffers always retain the allocation base (offset zero), so storing the id
// is lossless and removes four bytes from every Chunk.
using TrlEntriesHandle = uint32_t;
inline constexpr uint64_t kTrlEntriesRuntimeTag = UINT64_C(1) << 63;
inline TrlEntriesHandle TrlEntriesHandleFromRuntime(uint64_t h) {
    return (h & kTrlEntriesRuntimeTag) == 0
        ? 0
        : static_cast<TrlEntriesHandle>((h >> 32) & UINT64_C(0x7fffffff));
}
inline uint64_t TrlEntriesRuntimeHandle(TrlEntriesHandle h) {
    return h == 0 ? 0 : kTrlEntriesRuntimeTag | (static_cast<uint64_t>(h) << 32);
}
inline TrlEntriesHandle TrlEntriesAlloc(size_t n) {
    return TrlEntriesHandleFromRuntime(rinne_halloc(n));
}
inline TrlEntriesHandle TrlEntriesRealloc(TrlEntriesHandle h, size_t n) {
    return TrlEntriesHandleFromRuntime(
        rinne_hrealloc(TrlEntriesRuntimeHandle(h), n));
}
inline void TrlEntriesFree(TrlEntriesHandle h) {
    rinne_hfree(TrlEntriesRuntimeHandle(h));
}
inline size_t TrlEntriesRequestBlockSize(size_t n) {
    return rinne_request_block_size(n);
}
inline size_t TrlEntriesHandleSlotBytes() {
    return rinne_handle_entry_size();
}
inline size_t TrlEntriesBlockSize(TrlEntriesHandle h, size_t requested) {
    return h == 0 ? 0 : std::max(
        requested, rinne_block_size(TrlEntriesRuntimeHandle(h)));
}
#endif

// TRLMap::GetMemoryBreakdown walks every chunk without chunk locks (a
// diagnostic sample; it must not delay writers or segment reclamation), so it
// reads elementCount and entries_handle while lock holders change them. Each
// such store and load is one aligned 4-byte mov. ThreadSanitizer builds make
// them relaxed atomics so TSan checks them as atomics. Release builds keep
// plain accesses: as relaxed atomics the compiler stopped merging the adjacent
// entries_handle/elementCount stores and changed 57 TRLMap functions
// (2026-11-04 object comparison).
#if defined(__SANITIZE_THREAD__)
#define AXIOM_TRL_CHUNK_STORE(field, value) __atomic_store_n(&(field), (value), __ATOMIC_RELAXED)
#define AXIOM_TRL_CHUNK_LOAD(field) __atomic_load_n(&(field), __ATOMIC_RELAXED)
#else
#define AXIOM_TRL_CHUNK_STORE(field, value) ((field) = (value))
#define AXIOM_TRL_CHUNK_LOAD(field) (field)
#endif

// Chunk represents one bitmap region of kTrlSlotsPerChunk bits in the global slot space.
// Each chunk contains entry data with fixed-width entries
struct Chunk {
    static constexpr size_t kBitmapBytes = kTrlChunkBitmapBytes;
    std::array<uint8_t, kBitmapBytes> bitmap; // kTrlSlotsPerChunk-slot bitmap for this chunk
    TrlEntriesHandle entries_handle = 0; // Rinne id (or malloc pointer in allocator A/B mode)
    uint32_t elementCount = 0;
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
    // malloc pointers do not encode their requested size. Keep the capacity
    // only in allocator A/B builds; Rinne derives it from the handle's class.
    uint32_t capacityBytes = 0;
#endif

    Chunk() = default;
    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;

    // Move transfers the handle and nulls the source so the destructor frees it exactly once.
    Chunk(Chunk&& o) noexcept
        : bitmap(o.bitmap), entries_handle(o.entries_handle),
          elementCount(o.elementCount)
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
          , capacityBytes(o.capacityBytes)
#endif
    {
        AXIOM_TRL_CHUNK_STORE(o.entries_handle, TrlEntriesHandle{0});
    }
    Chunk& operator=(Chunk&& o) noexcept {
        if (this != &o) {
            if (entries_handle != 0) TrlEntriesFree(entries_handle);
            bitmap = o.bitmap;
            AXIOM_TRL_CHUNK_STORE(entries_handle, o.entries_handle);
            AXIOM_TRL_CHUNK_STORE(elementCount, o.elementCount);
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
            capacityBytes = o.capacityBytes;
#endif
            AXIOM_TRL_CHUNK_STORE(o.entries_handle, TrlEntriesHandle{0});
        }
        return *this;
    }

    ~Chunk() {
        if (entries_handle != 0) {
            TrlEntriesFree(entries_handle);
        }
    }
};

#ifndef AXIOM_TRLMAP_MALLOC_ENTRIES
static_assert(AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 != 10 || sizeof(Chunk) == 136,
              "default Rinne Chunk layout changed unexpectedly");
#endif

inline size_t TrlChunkEntriesCapacity(const Chunk& chunk) {
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
    return chunk.entries_handle == 0 ? 0 : chunk.capacityBytes;
#else
    return TrlEntriesBlockSize(chunk.entries_handle, 0);
#endif
}

inline void TrlChunkSetEntriesCapacity(Chunk& chunk, size_t bytes) {
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
    chunk.capacityBytes = static_cast<uint32_t>(bytes);
#else
    (void)chunk;
    (void)bytes;
#endif
}

// Writers and the unlocked statistics walk; see AXIOM_TRL_CHUNK_STORE above.
inline void TrlStoreElementCount(Chunk& chunk, uint32_t count) {
    AXIOM_TRL_CHUNK_STORE(chunk.elementCount, count);
}
inline void TrlStoreEntriesHandle(Chunk& chunk, TrlEntriesHandle handle) {
    AXIOM_TRL_CHUNK_STORE(chunk.entries_handle, handle);
}
inline uint32_t TrlLoadElementCountUnlocked(const Chunk& chunk) {
    return AXIOM_TRL_CHUNK_LOAD(chunk.elementCount);
}
// A handle read here can be freed and recycled before the size lookup; the
// lookup reads the always-mapped handle table, so the worst case is a wrong
// size in that one sample.
inline size_t TrlChunkEntriesCapacityUnlocked(const Chunk& chunk) {
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
    return AXIOM_TRL_CHUNK_LOAD(chunk.entries_handle) == 0
        ? 0 : AXIOM_TRL_CHUNK_LOAD(chunk.capacityBytes);
#else
    return TrlEntriesBlockSize(AXIOM_TRL_CHUNK_LOAD(chunk.entries_handle), 0);
#endif
}

// TRLMap represents a Temporally-Regenerative Lookahead map
// This is a chunked bitmap structure for efficient key-to-bucket mapping
class TRLMap {
public:
    // Configuration for one level segment inside a segmented TRLMap.
    // Levels are append-only (you can only add deeper levels at the end).
    // Each level owns a contiguous slot range of size 2^bitSpacePower.
    struct LevelConfig {
        uint8_t bitSpacePower = 0;   // number of hash bits used for the level's slot index
        uint8_t lookaheadBits = 0;   // number of stored lookahead bits for entries in this level
        uint8_t valueBits = 0;       // width of stored value bits for entries in this level
        uint16_t valueMin = 0;       // inclusive value routing range (to choose this level on Put)
        uint16_t valueMax = 0;       // inclusive
        // Alternate valid lookahead width live in this level.  Activity is a
        // separate bit because zero is a real (and important) exhausted-width
        // generation that a full-hash compaction must be able to regenerate.
        // MUST live on the CONFIG, not on LevelState: LevelState is rebuilt from the config
        // by BuildLevelStatesFromConfigs on every widen/governor episode, so a LevelState
        // field is silently dropped -- which left value_widths at full with narrow entries
        // and no alternate to match them (measured: 10,144,002 of 11,272,192 keys
        // unreadable). RebuildLayoutForConfigs copies cfg wholesale, so this survives.
        uint8_t alt_width = 0;
        bool alt_width_active = false;
        bool read_suppressed = false;  // write-only spare during bottom birth
        bool refresh_membership_valid = false;
        // A refresh changes only named values, not every value sharing this
        // level. The common singleton uses inline metadata and no allocation.
        uint16_t refresh_value = 0;
        // Initial per-value policy, and the derived mask in GetLevelLayout().
        // Live values below kTrlMaxValueId use the fixed atomic lifetime bitmap,
        // not a potentially stale copy of this mask in an RCU layout.
        uint64_t read_suppressed_values = 0;
        struct RefreshMembers {
            uint16_t value_min = 0;  // original anchor, independent of rebases
            std::vector<uint64_t> bits;
        };
        // Immutable across RCU/config copies. Only multi-value groups allocate
        // a bitmap: ceil(value-span/64) words, at most 8192 payload bytes.
        // Transient epoch metadata is not part of the durable layout format.
        std::shared_ptr<const RefreshMembers> refresh_members;

        bool RefreshesValue(uint16_t value) const noexcept {
            if (!alt_width_active || !refresh_membership_valid ||
                value < valueMin || value > valueMax)
                return false;
            if (!refresh_members) return value == refresh_value;
            if (value < refresh_members->value_min) return false;
            const size_t local = static_cast<size_t>(
                value - refresh_members->value_min);
            return local / 64u < refresh_members->bits.size() &&
                (refresh_members->bits[local / 64u] &
                 (uint64_t{1} << (local % 64u))) != 0;
        }
    };

    // Continuation-bit stats for one chunk.
    // In the current encoding, each non-empty slot contributes exactly one entry with
    // continuation_bit = 1 (the slot boundary), and the remaining entries in that slot
    // have continuation_bit = 0.
    struct ChunkContinuationStats {
        uint64_t chunkIdx = 0;
        uint32_t entryCount = 0;          // Chunk::elementCount
        uint32_t nonEmptySlots = 0;       // popcount of bitmap bits for this chunk (kTrlSlotsPerChunk slots)
        uint32_t continuationOnes = 0;    // scanned from chunk entry bitstream
        uint32_t continuationZeros = 0;   // = entryCount - continuationOnes
        bool continuationOnesMatchesNonEmptySlots = false;

        double p1 = 0.0;                  // continuationOnes / entryCount
        double avgEntriesPerNonEmptySlot = 0.0; // entryCount / nonEmptySlots
        double binaryEntropyBitsPerEntry = 0.0; // h2(p1), upper bound for optimal coding
    };

    // Debug/introspection snapshot for one level's layout inside the global slot space.
    struct LevelLayout {
        uint32_t levelIdx = 0;
        LevelConfig cfg{};
        uint64_t baseSlot = 0;
        uint64_t slotCount = 0;
        uint64_t baseChunk = 0;
        uint64_t chunkCount = 0;
        uint32_t bitsPerEntry = 0;
        uint8_t minValueWidth = 0;   // min over value_widths (effective K = bsp + this)
        uint8_t maxValueWidth = 0;
    };

    // Expected average packed entries per chunk assuming keys hash uniformly into the level's
    // 2^bitSpacePower slot space (e.g. XXH3): elements_level / num_chunks_level, with
    // num_chunks = ceil(2^bsp / kTrlSlotsPerChunk).
    struct LevelChunkLoadEstimate {
        uint64_t num_slots = 0;                 // 2^bitSpacePower
        uint64_t num_chunks = 0;
        uint64_t num_elements = 0;
        double avg_elements_per_chunk = 0.0;
    };

    struct MultiLevelChunkLoadEstimate {
        std::vector<LevelChunkLoadEstimate> per_level;
        uint64_t total_chunks = 0;
        uint64_t total_elements = 0;
        double global_avg_elements_per_chunk = 0.0;
    };

    explicit TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits = 8, uint8_t valueBits = 8,
                    size_t persistenceWriterCount = 1,
                    const std::string& trlmapDir = "",
                    bool enableCheckpointWorker = false,
                    double replayTargetFpr = 0.0,
                    uint32_t regenerationKeffFloor = 0,
                    size_t replayPipelineBytes = 0,
                    DiagnosticContext diagnostics = {},
                    IoRetryContext* owner = nullptr);

    // Segmented multi-level constructor.
    // NOTE: Persistence/checkpoint/replay is currently only supported for the single-level
    // constructor. Multi-level mode is in-memory only for now.
    explicit TRLMap(const std::vector<LevelConfig>& levels,
                    size_t persistenceWriterCount = 1,
                    const std::string& trlmapDir = "",
                    bool enableCheckpointWorker = false,
                    double replayTargetFpr = 0.0,
                    uint32_t regenerationKeffFloor = 0,
                    size_t replayPipelineBytes = 0,
                    DiagnosticContext diagnostics = {},
                    IoRetryContext* owner = nullptr);

    ~TRLMap();
    DiagnosticContext Diagnostics() const noexcept { return diagnostics_.context(); }
    // Borrowed immutable owner for cold persistence helpers. An unbound map
    // does not implicitly belong to another database's ambient thread scope.
    IoRetryContext* IoRetryOwner() const noexcept { return io_retry_owner_; }

    TRLMap(const TRLMap&) = delete;
    TRLMap& operator=(const TRLMap&) = delete;
    TRLMap(TRLMap&&) = delete;
    TRLMap& operator=(TRLMap&&) = delete;

    std::vector<uint16_t> Get(const uint8_t* key, size_t keyLen);
    // Match the point resolver's inline lease storage, with dynamic growth for
    // larger results. This is temporary storage, not a candidate limit or a
    // change to the packed map. No per-thread capacity survives a lookup.
    using ReadCandidates = absl::InlinedVector<uint16_t, 8>;
    void GetInto(const uint8_t* key, size_t keyLen, ReadCandidates& result);
    void GetBatch(const Slice* keys, size_t count, std::vector<uint16_t>* results);
    // Same lookup from a precomputed hash (diagnostics: lets the harness
    // probe bit-flipped hashes to detect mis-addressed entries).
    std::vector<uint16_t> GetByHash(uint64_t hash);
    // LEVEL-SCOPED candidate lookup, for lazy newest-first reads. Tier order IS
    // recency order (tier 0 is strictly newer than tier 1), so a caller can scan
    // level 0, probe those buckets, and only descend when they miss -- instead of
    // walking every level to build a candidate set it usually does not need.
    // Candidates cannot simply be truncated: a deeper route is the fallback when
    // the newest bucket was compacted away under the reader, which is why the
    // CALLER must drive the descent (only it knows whether the disk probe hit).
    // onlyLevel == kAllLevels reproduces the eager all-levels behaviour exactly.
    static constexpr uint32_t kAllLevels = 0xFFFFFFFFu;
    std::vector<uint16_t> GetByHashInLevel(uint64_t hash, uint32_t onlyLevel);
    void GetByHashInto(uint64_t hash, ReadCandidates& result,
                       uint32_t onlyLevel = kAllLevels);
    uint32_t LevelCount() const;

    // ── SAMPLED DUPLICATION OBSERVER ────────────────────────────────────────
    // Read-only sizing input. It answers, BEFORE a merge runs: what fraction of
    // the keys sitting in `src_level` is ALREADY routed in `dst_level`? The
    // output of merging the two is n_dst + n_src*(1 - dup_rate), so this is
    // exactly what the destination's slot count has to be sized from.
    //
    // The alternative — the realized gained/inputs of the PREVIOUS merge — is
    // one merge stale and 1.00 on first use, and that default is what bought a
    // spare slot bit at 100M (n_res 87.65M + n_batch 38.98M at ratio 1.00 sized
    // bsp28 for a true output of 100M, doubling the slot space for the entire
    // generation). Duplication is observable a whole generation earlier, at the
    // moment each key is INSERTED into src and its hash is already in hand.
    //
    //     P(match) = P(true duplicate) + P(false match)
    //
    // The false term is NOT computed from n/2^K here. For every sampled hash a
    // DECOY hash is probed against the same level at the same instant; a decoy
    // is a non-member with probability 1 - n/2^64, so its match rate IS the
    // empirical false-match rate at the destination's actual per-value widths.
    // That matters because widths decay away from the configured K (see
    // docs/trlmap_lookahead_registry.md), so the analytic term drifts while the
    // measured one cannot. GetDupEstimate reports both for comparison.
    //
    // State is four counters per level: per-config, never per-item. Cost is one
    // probe pair per `AXIOM_DUP_SAMPLE` (default 128) keys inserted into an
    // ARMED level only; unarmed levels pay one relaxed load.
    void ArmDupWatch(uint32_t src_level, uint32_t dst_level);
    // Move the watch to a destination holding the SAME key population, keeping
    // the samples already taken. A bottom merge rewrites its resident into the
    // other half, so mid-generation the correct thing to probe changes level
    // without changing content -- and the old half is emptied at commit, which
    // would otherwise collapse the hit rate to zero for the rest of the
    // generation. Not the same as re-arming: re-arming discards.
    void RetargetDupWatch(uint32_t src_level, uint32_t dst_level);
    void ClearDupWatch(uint32_t src_level);
    struct DupEstimate {
        uint64_t samples = 0;       // real hashes probed
        uint64_t hits = 0;          // real hashes that matched in dst
        uint64_t decoy_hits = 0;    // decoy hashes that matched (measured FPR)
        double   dup_rate = 0.0;    // clamp01((hits - decoy_hits) / samples)
        double   fpr_measured = 0.0;
        double   fpr_analytic = 0.0;  // n_dst / 2^(bsp+la), for comparison only
        uint32_t dst = kAllLevels;
        bool     valid = false;     // enough samples to act on
    };
    DupEstimate GetDupEstimate(uint32_t src_level) const;
    // Diagnostic: raw linear scan of the hash's routed chunk in every level,
    // bypassing run-location entirely. Reports every entry whose stored la
    // matches this hash at the entry's value width, with its slot position.
    // Distinguishes 'entry absent' from 'read cannot locate it'.
    std::string DebugScanChunkForHash(uint64_t hash);
    // Bounded history of structural layout events (widen/narrow/rela/add
    // level).  Populated off the read path and dumped only on a read autopsy.
    std::string DebugRecentEvents() const;

    void Put(const uint8_t* key, size_t keyLen, uint16_t value,
             const std::string& sstable_id = std::string());

    // Batched insert for flush/compaction: same candidate SET as calling Put
    // once per hash, but each touched chunk is rebuilt in ONE linear
    // decode-merge-encode pass instead of per-key tail shifts — per-key insert
    // pays O(chunk bytes) in ShiftBits per key (measured ~20% of process
    // cycles under sustained load), the batch pays it once per chunk per
    // batch. The batch is sorted by hash and sections are cut at CHUNK
    // boundaries (arch v2 4d), so within a slot distinct hashes stack in hash
    // order, not array order — probe order among same-slot aliases is the only
    // observable difference. `hashes` is scratch (sorted in place). Chunks
    // redirected by an in-flight migration fall back to the per-key path
    // (rare, correct).
    void PutHashBatch(uint64_t* hashes, size_t n, uint16_t value,
                      const std::string& sstable_id = std::string(),
                      bool replace = false, bool append_to_run = false);
    // The dense rebuild itself. `presorted` is reserved for bounded transfer,
    // which has already sorted and uniqued its reconstructed fingerprints.
    void PutHashBatchDirect(uint64_t* hashes, size_t n, uint16_t value,
                            const std::string& sstable_id = std::string(),
                            bool replace = false, bool append_to_run = false,
                            bool presorted = false, bool width_frozen = false,
                            bool observe_cardinality = true);
    // Import owns an unpublished, isolated generation. Observe the original
    // witness stream before regrouping insertion by hash; sorting must not
    // change the duplication sampler's arrival-order stride. The grouping
    // path is unavailable when a configured insert delta owns observations.
    bool CanGroupExternalHashInsertion() const { return delta_cap_ == 0; }
    void ObserveExternalHashBatch(const uint64_t* hashes, size_t n, uint16_t value);
    void PutObservedExternalHashBatch(uint64_t* hashes, size_t n, uint16_t value);
    // Compaction domain transfer variant. The caller must hold
    // AcquireSweepWidthFreeze(); this preserves ordinary live-entry accounting
    // without recursively acquiring the width freeze.
    void PutHashBatchWidthFrozen(uint64_t* hashes, size_t n, uint16_t value);
    // Consume one readable compaction frontier directly from the merge's
    // compact provenance stream. `masks` has mask_bytes per hash and bit i
    // denotes one physical contributor under input_values[i]. The pair stream
    // is radix-ordered once in place, output coverage is first established by
    // insertion or stable-witness reuse, then exact source multiplicity is
    // retired without constructing and sorting a separate hash vector for
    // every input run. Caller holds
    // AcquireSweepWidthFreeze(). When an input contributor already carries the
    // output's stable logical value, one such witness is retained (or refreshed
    // in place during a width epoch) instead of inserting an identical witness
    // and immediately deleting the old one.
    struct PublishedChunkLockStats {
        uint64_t acquisitions = 0;
        uint64_t contended = 0;
        uint64_t wait_ns = 0;
        uint64_t hold_ns = 0;
        // Packed insertion/removal work. These counts expose repeated chunk reconstruction directly:
        // one acquisition can reread and rewrite a much larger resident run
        // than the frontier which triggered it.
        uint64_t resident_entries_read = 0;
        uint64_t result_entries_written = 0;
        uint64_t allocated_bytes = 0;
        uint64_t inplace_chunks = 0;
        uint64_t inplace_newcomers = 0;
        uint64_t inplace_allocation_bytes_avoided = 0;
        uint64_t stream_chunks = 0;
        uint64_t split_fused_parents = 0;
        uint64_t split_fused_newcomers = 0;
        uint64_t split_fused_resident_entries = 0;
        uint64_t split_fused_peak_bytes = 0;
        uint64_t split_fused_limit_bytes = 0;
    };
    struct PublishedRelocationStats {
        uint64_t discarded_records = 0; // covered tombstones: no destination witness
        uint64_t source_routes = 0;   // physical contributors consumed
        uint64_t inserted_routes = 0;
        uint64_t reused_routes = 0;
        uint64_t refreshed_routes = 0;
        uint64_t fused_routes = 0;
        uint64_t removed_routes = 0;
        uint64_t deferred_routes = 0;
        uint64_t sort_ns = 0;
        uint64_t insert_ns = 0;
        uint64_t fused_ns = 0;
        uint64_t refresh_ns = 0;
        uint64_t remove_ns = 0;
        PublishedChunkLockStats insert_locks;
        PublishedChunkLockStats fused_locks;
        PublishedChunkLockStats remove_locks;
    };
    PublishedRelocationStats RelocatePublishedHashBatchWidthFrozen(
        uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
        uint16_t output_value, const std::vector<uint16_t>& input_values,
        int32_t deferred_source_level = -1,
        bool packed_sources_only = false,
        // Caller-proven constant high-hash bits in this batch (0..64). This
        // skips only redundant full-byte sort passes, not any route mutation.
        unsigned known_prefix_bits = 0,
        // One extra provenance bit, immediately after the input bits, marks
        // a covered tombstone. Retire every contributor without inserting or
        // retaining a destination route. Caller must publish absence first.
        bool has_discard_bit = false);
    // Complete the whole-level ownership transition opened by relocation with
    // `deferred_source_level`. The caller has already made every destination
    // route readable and joined every relocation task. Exact journal
    // provenance must cover the complete resident source population; only then
    // is the level reset once instead of rebuilding its chunks per source key.
    // `transient_duplicate_routes` is the destination population held outside
    // normal accounting while source and destination coexist.
    uint64_t RetirePublishedRouteSourceLevel(
        uint32_t source_level, uint64_t expected_routes,
        uint64_t transient_duplicate_routes);
    // A whole-source retirement epoch closes the source writer gate once and
    // pins that level's physical geometry while disjoint high-hash domains are
    // cleared in parallel. Empty chunk-table segments are detached at Finish,
    // after every domain has joined, and reclaimed behind one RCU grace period.
    // The token is RAII: destroying an unfinished token performs Finish.
    class PublishedSourceRetirementEpoch {
    public:
        ~PublishedSourceRetirementEpoch();
        PublishedSourceRetirementEpoch(
            PublishedSourceRetirementEpoch&&) noexcept;
        PublishedSourceRetirementEpoch& operator=(
            PublishedSourceRetirementEpoch&&) noexcept;
        PublishedSourceRetirementEpoch(
            const PublishedSourceRetirementEpoch&) = delete;
        PublishedSourceRetirementEpoch& operator=(
            const PublishedSourceRetirementEpoch&) = delete;

    private:
        struct Impl;
        explicit PublishedSourceRetirementEpoch(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> impl_;
        friend class TRLMap;
    };
    std::unique_ptr<PublishedSourceRetirementEpoch>
    BeginPublishedRouteSourceRetirement(uint32_t source_level);
    uint64_t RetirePublishedRouteSourceDomain(
        PublishedSourceRetirementEpoch& epoch, unsigned domain_bits,
        uint64_t domain, uint64_t expected_routes,
        uint64_t transient_duplicate_routes);
    void FinishPublishedRouteSourceRetirement(
        PublishedSourceRetirementEpoch& epoch) noexcept;
    // Complete one alias-closed high-hash ownership domain opened by
    // relocation with `deferred_source_level`. Every destination record for
    // this domain has committed and no later producer may append to it.
    // Domain boundaries must fall on whole source chunks; the source range is
    // then population-checked and cleared once, avoiding per-key repacks while
    // allowing its entry buffers and empty segments to retire progressively.
    uint64_t RetirePublishedRouteSourceDomain(
        uint32_t source_level, unsigned domain_bits, uint64_t domain,
        uint64_t expected_routes, uint64_t transient_duplicate_routes);
    // Conservative peak temporary storage inside the primitive. The compact
    // journal buffers owned by the caller are not included.
    static uint64_t PublishedRelocationScratchUpperBound(
        size_t output_count, size_t mask_bytes, bool stable_reuse_possible,
        bool packed_sources_only = false);
    // Allocator-visible temporary map storage which one relocation task can
    // require inside a chunk-aligned hash domain. This includes the old/new
    // overlap of a packed chunk replacement and, when the named levels cross
    // a lazy widen, the largest authoritative parent's successor payload plus
    // split metadata/workspace. The caller adds this to the same admission
    // gate as its journal buffers and held destination growth.
    uint64_t PublishedRelocationMapTransientUpperBound(
        unsigned domain_bits, uint64_t domain, uint16_t output_value,
        const std::vector<uint16_t>& input_values);
    // Number of leading hash bits identifying a whole source chunk for all of
    // `values`. The caller must hold AcquireSweepWidthFreeze(). A transfer
    // domain using no more than this many bits cannot split an alias class.
    // Streaming callers also include authoritative lazy-widen parents: two
    // successor domains must not concurrently claim their common old parent.
    unsigned MinChunkPrefixBitsWidthFrozen(
        const std::vector<uint16_t>& values,
        bool include_lazy_parents = false) const;
    // Exact commit check for a shared physical level. Returns the number of
    // packed entries whose value is in `values`; caller holds the width freeze.
    uint64_t CountPackedEntriesForValuesWidthFrozen(
        const std::vector<uint16_t>& values) const;
    // Delta cap in entries. 0 = fold every batch immediately, i.e. behaviour
    // identical to having no delta at all.
    void SetInsertDeltaCap(size_t entries) { delta_cap_ = entries; }
    size_t InsertDeltaEntries() const {
        return delta_entries_.load(std::memory_order_relaxed);
    }
    // Route-flip sweeps hold this SHARED across their whole insert+remove
    // span. LOAD-BEARING for read safety: the sweep's insert-before-remove
    // alias protection requires level widths pinned from the first insert to
    // the last remove — a widen/narrow/rela completing MID-SWEEP grows the
    // la-alias net, letting removals take entries of keys the insert pass
    // never covered (measured: permanent route loss, 10-121 unrecovered read
    // misses per 50M churn run at flush-threads 4). Width changers take it
    // EXCLUSIVE and simply defer a few seconds — consistent with the
    // burst-stable governor's deferral under active compaction. Sweeps never
    // block on width changers (batch mutations use migration fallbacks), so
    // there is no cycle.
    std::shared_lock<std::shared_mutex> AcquireSweepWidthFreeze() {
        return std::shared_lock<std::shared_mutex>(width_freeze_);
    }
    // One bounded slice of PutHashBatch under its own RCU read section.
    // PUT sections MUST be bounded: a batch-length section holds the RCU
    // grace period open for the batch's whole duration, and a widen's
    // RebuildLayoutForConfigs waits on that grace period (measured 45-65s
    // whole-system stall when a flush batch crossed an L0 migration).
    void PutHashBatchSection(uint64_t* hashes, size_t n, uint16_t value,
                             bool replace = false, bool append_to_run = false,
                             bool width_frozen = false);
    // Compaction-only destination install over the already sorted relocation
    // stream. `retained_actions == nullptr` means every hash is a newcomer;
    // otherwise only action 0 is inserted. Geometry is pinned by the caller's
    // sweep freeze, so chunk/slot/lookahead are derived as the stream is
    // consumed instead of materialising PutHashBatchSection's 32-byte routing
    // record per hash. A first-touch one-bit lazy parent can emit its final
    // children directly, within the same overlap plus destination-debt gate.
    // Passing allow_fused_lazy_split=false retains the unfused reference path.
    void PutPublishedHashBatchWidthFrozen(
        const uint64_t* hashes, const uint8_t* retained_actions, size_t n,
        size_t insert_count, uint16_t value, bool append_to_run,
        PublishedChunkLockStats* lock_stats,
        bool allow_fused_lazy_split = true);
    // REMOVE batches are deliberately ONE section (never slice them): the
    // caller's replacement-coverage proof is relative to registry widths
    // pinned across the whole batch — see RemoveRoutesByHashBatch in the .cpp.
    void RemoveRoutesByHashBatchSection(const uint64_t* hashes, size_t n,
                                        const std::vector<uint16_t>& values,
                                        bool exact_shrink = false);

    // Compaction primitive: for this key, remove one entry per old_value, then insert one entry
    // for new_value (the compacted output run). Call once per key during merge.
    // When sstable_id is non-empty, appends the key's hash to that segment (same as Put), so
    // TakeSstableSegment can persist it; the append is atomic with the insert.
    void Compact(const uint8_t* key, size_t keyLen, uint16_t new_value,
                 const std::vector<uint16_t>& old_values,
                 const std::string& sstable_id = std::string());

    // Deferred route flip, by hash (post-registration sweep): insert one
    // entry for new_value, remove up to one entry per old_value. No segment
    // append. Safe to call with old_values the key was never in (removes
    // tolerate misses) — used with the merge's FULL input list, sound because
    // a merge consumes its inputs entirely: every input route must die and
    // every output key gets exactly one insert, so la-aliased removals only
    // redistribute which interchangeable same-value entry dies.
    void CompactHash(uint64_t hash, uint16_t new_value,
                     const std::vector<uint16_t>& old_values);

    // Append a key hash to an sstable's .trl segment (merge loop: segments
    // are written during the merge; route flips happen after registration).
    void AppendHashToSegment(uint64_t hash, const std::string& sstable_id);
    // Bulk variant: one shard lock + one map lookup for the whole batch.
    // Callers that emit millions of hashes (merge partitions) buffer locally
    // and flush through this before the segment is Taken.
    void AppendHashesToSegment(const uint64_t* hashes, size_t n, const std::string& sstable_id);

    // Assert the safety property behind the truncated .trl hash width: a segment
    // must carry at least K bits, or removal matches on a SHORTER lookahead than
    // the index stores and the alias net grows beyond what the sweep's insert pass
    // covered -- the exact condition RemoveRoutesByHashBatch documents as measured
    // route loss. Unreachable by construction (see trl_segment_hash_bits_), so
    // this exists to make the impossible case loud instead of silent. Cheap: one
    // RCU deref per loaded segment, not per hash. stored_bits == 64 returns
    // immediately (pre-truncation segments).
    void CheckSegmentHashWidth(uint32_t stored_bits) const;
    uint64_t NarrowSegmentEvents() const {
        return trl_narrow_segment_events_.load(std::memory_order_relaxed);
    }

    // Remove up to one route per (hash, value) — the removal half of the
    // deferred flip's SECOND pass. Tolerates misses. Must only run after
    // every affected key's replacement route exists (sweep pass 1): removal
    // matching is lookahead-lossy, so an la-aliased neighbor's same-listed-
    // value entry can die in this key's call — harmless iff that neighbor
    // already holds its output route (global insert-before-remove; the
    // per-key version of this hazard produced 112 real read misses in one
    // 20.7M-key sweep before the two-pass split).
    void RemoveRoutesByHash(uint64_t hash, const std::vector<uint16_t>& values);

    // Batched removal half of the sweep: routes all hashes per level, groups
    // by chunk, and repacks each touched chunk ONCE in place — versus the
    // per-hash version's one lock round-trip per hash, which convoys against
    // flush-side chunk rebuilds under load (measured: a 5.5M-key remove pass
    // took 305s at peak write traffic, stalling writers to 6.7k puts/s; the
    // same pass off-peak takes ~12s). ONLY safe after the sweep's insert
    // pass: removal matching is lookahead-lossy and a removal may take an
    // la-aliased neighbor's same-listed-value entry — harmless iff every
    // possible victim already holds its output route (global
    // insert-before-remove). Sparse chunk groups fall back per-hash.
    void RemoveRoutesByHashBatch(const uint64_t* hashes, size_t n,
                                 const std::vector<uint16_t>& values);
    // Incremental exact-provenance removal. Unlike the whole-run retirement
    // API above, this must not zero per-value population accounting because
    // later contributor batches still retain live entries under the same value.
    void RemoveRoutesByHashBatchIncremental(const uint64_t* hashes, size_t n,
                                            const std::vector<uint16_t>& values);
    // Provenance-preserving incremental retirement for a readable output
    // frontier. hashes_by_value[i] contains exactly one hash for every
    // physical record contributed by values[i]. For any fixed value and
    // truncated alias class, retiring p contributors decrements its anonymous
    // route multiplicity by p; therefore an unprocessed source record remains
    // routable without requiring global output insertion first. The caller
    // must publish the corresponding destination records, insert their routes,
    // and hold AcquireSweepWidthFreeze() before invoking this method. Values in
    // one physical level are retired in one chunk repack rather than rescanning
    // that level once per source run. The hash vectors are scratch: the
    // implementation sorts them in place before its linear merge.
    void RemoveRoutesByHashBatchesIncremental(
        std::vector<std::vector<uint64_t>>& hashes_by_value,
        const std::vector<uint16_t>& values);
    // Conservative peak scratch used by the incremental removal kernel for
    // per-value radix sorting and the packed remove-item stream. The caller
    // already owns the hash vectors and accounts them separately.
    static uint64_t IncrementalRemovalScratchUpperBound(
        const std::vector<size_t>& hashes_per_value);

    // Rewrite exactly one matching route per hash to this value's current full
    // lookahead width. Hashes MUST be sorted: the implementation consumes all
    // requests for a chunk in one visit, preventing a later batch from selecting
    // an entry already refreshed through the alternate-width match. Returns
    // false if any request could not consume one distinct entry.
    bool RefreshRoutesByHashBatch(const uint64_t* hashes, size_t n, uint16_t value);

    // Establish a packed-storage epoch boundary.  Width refresh operates on
    // packed runs, while ordinary inserts may still be visible from the
    // bounded delta; drain that delta before counting or re-witnessing a
    // stable resident generation.
    void DrainInsertDelta();

    // A stable single-value level is not regenerated by changing bucket ids.  Begin a
    // bounded mixed-width epoch so a compaction that already streams every resident hash
    // can re-witness those entries at the level's current full lookahead width.  Readers
    // accept both encodings until FinishValueWidthRefresh publishes the all-full registry.
    bool BeginValueWidthRefresh(uint16_t value);
    // Members must share one old width, including zero. Finish on any member
    // closes the whole group after the caller has drained every member.
    bool BeginValueWidthRefreshGroup(const std::vector<uint16_t>& values);
    bool ValueWidthRefreshActive(uint16_t value) const;
    void FinishValueWidthRefresh(uint16_t value);

    // Move the complete fingerprint set of a quiescent consumed level into an
    // existing destination level, retargeted to one value. The source itself
    // supplies the known high hash bits; no .trl reread or item-scaled hash
    // list is used. Work is bounded to one source chunk. Returns false without
    // mutation when any live source width cannot express the destination
    // quotient+lookahead requirement.
    bool TransferLevelFingerprints(uint32_t source_level, uint32_t destination_level,
                                   uint16_t destination_value);
    bool CanTransferLevelFingerprints(uint32_t source_level,
                                      uint32_t destination_level,
                                      uint16_t destination_value);
    uint32_t MinLiveKnownBits(uint32_t level_idx);

    // Append a deeper level segment.
    // Multi-level mode only.
    bool AddLevel(const LevelConfig& level);

    // Arch v2 4e: level ping-pong reset.
    // Attach storage to a dormant level slot (call BEFORE any value lands in
    // it). Idempotent; returns false only on allocation failure.
    bool ActivateLevelSegments(uint32_t level_idx);

    // ─── Bottom relabel (in-place generation flip) ──────────────────────────
    // Retarget an ENTIRE single-value level at a new run id without touching one entry.
    //
    // WHY THIS IS SOUND, AND ONLY HERE. The growing bottom is built with valueBits == 0 and
    // valueMin == valueMax (database.cpp:284-296): the value is NOT stored in the entry
    // stream, it is reconstructed as cfg.valueMin + Unpack(0). So for this level shape the
    // run id is CONFIG, not data, and swapping it retargets every route at once. With
    // valueBits > 0 the id is packed into every entry and a relabel would silently
    // mis-decode the whole level -- hence the hard reject below.
    //
    // WHAT IT REPLACES. A bottom merge consumes its resident half entirely, so today the
    // body inserts one route per output key into the spare half and the commit wipes the
    // old half (ResetLevelSlot on consumed_level_idx2). MEASURED at 100M fixed keyspace:
    // 90.8% of the destination's population is already resident, and source and destination
    // geometry are identical (bsp27/la5 both ends). Relabel turns that whole exchange into
    // an O(1) config swap; only keys NOT already resident still need an insert.
    //
    // The new id is swapped WITH the level that currently owns it (the empty sibling half),
    // so ids stay unique and LevelForValue -- a linear scan over explicit ranges -- keeps
    // resolving. Refuses unless that sibling is genuinely empty and unwritten.
    //
    // Returns false (changing nothing) if any precondition fails; callers fall back to the
    // insert-and-reset path.
    bool RelabelLevelValue(uint32_t level_idx, uint16_t new_value);
    // Move every packed route from an equally-shaped staging level into a
    // resident level, splicing corresponding quotient-filter runs.  Source is
    // emptied chunk-by-chunk; peak duplication is one successor chunk, never
    // another resident-sized level.  Used by in-place bottom birth after the
    // output becomes readable.
    void SetLevelReadSuppressed(uint32_t level_idx, bool suppressed);
    // For values <4096 this is an allocation-free atomic visibility gate, NOT
    // a reader-retirement barrier. Publish output metadata before enabling and
    // enable before source-route removal. Physical retirement must separately
    // exclude unresolved readers and drain their acquired run leases.
    void SetValueReadSuppressed(uint16_t value, bool suppressed);

    // Would RelabelLevelValue succeed right now? The merge must know BEFORE its body runs,
    // because the body skips inserting the resident keys on the strength of the relabel
    // happening later -- if the relabel then refuses at commit, those routes are simply
    // gone. Same preconditions, no mutation.
    //
    // The ordering test is the one that actually bites: levels must have ASCENDING,
    // non-overlapping value ranges by level index (BuildLevelStatesFromConfigs rejects
    // otherwise), and the bottom's two ids alternate. So a relabel is only representable
    // when the populated level's new id keeps it ordered against both neighbours -- roughly
    // every other generation with a 2-id ping-pong. Refusing cleanly is correct; the caller
    // falls back to the insert-and-reset path for that merge.
    bool CanRelabelLevelValue(uint32_t level_idx, uint16_t new_value) const;

    // Grow a level until it can hold n_projected entries at kMemoryOptimalMaxFill, widening
    // one bit at a time through the existing incremental migration. Returns false (having possibly
    // widened partway) if it cannot get there -- the regeneration-debt gate blocks widening
    // once any live value's lookahead width has decayed to 0.
    //
    // REQUIRED BEFORE AN IN-PLACE GENERATION FLIP. Keeping a generation's entries in place
    // means the level inherits the MERGED population, ~2x what it was sized for. Measured
    // consequence of skipping it: bsp23 (8.39M slots) inheriting 10.95M entries, load
    // factor 1.31, quotient-filter runs that never terminate, zero forward progress.
    bool EnsureLevelCapacity(uint32_t level_idx, uint64_t n_projected);
    enum class RegenerationCapacityResult {
        kReady,
        kDeferred,
        kImpossible,
    };

    // Stable-bottom regeneration variant. The required quotient bits are
    // prepared as one bounded parent-local migration: compaction's first route
    // batch touching an old parent splits it into the disjoint successor
    // stores, then immediately writes full-width witnesses there. Untouched
    // parents are completed at FinishValueWidthRefresh. This preserves the
    // ordinary synchronous API above for callers that do not own a complete
    // full-hash regeneration.
    //
    // Prepare distinguishes a transiently occupied migration namespace from
    // a genuinely impossible geometry.  When a lazy intent already exists,
    // established_keff reports that intent's immutable K even if the global
    // target grew meanwhile; this fold executes the prepared transition and
    // the next bottom fold prepares the next K epoch.
    // An unrelated lazy migration does not defer a stable-value level whose
    // live capacity and requested contract are already ready. If either
    // needs geometry growth, it may publish its own independent migration.
    RegenerationCapacityResult PrepareLevelCapacityForRegeneration(
        uint32_t level_idx, uint64_t n_projected, uint32_t desired_keff = 0,
        uint32_t* established_keff = nullptr);
    bool EnsureLevelCapacityForRegeneration(uint32_t level_idx,
                                            uint64_t n_projected,
                                            uint32_t desired_keff = 0);

    // Prepare an ordinary multi-value destination for the population owned by
    // a compaction which has already been claimed. The bound contains only
    // routes resident in the destination plus routes consumed by that active
    // compaction; it is never a tier-lifetime or future-run reservation.
    //
    // Choose byte-minimal REACHABLE geometry: live values' actual valid bits
    // bound quotient growth. A larger desired K may require a wider remainder
    // field instead; allocating that field never regenerates resident bits.
    // Quotient growth is published as the same parent-local lazy
    // migration used by the governor. Compaction route batches split the old
    // parents they touch and immediately write into the successors, allowing
    // the migration to run inside the producing compaction instead of as a
    // serialized post-merge copy.
    // fresh_output_value, when supplied, is exclusively owned by this claim
    // and has no resident routes. Its full-hash stream starts at the current
    // contract width in the successor snapshot; old residents keep their
    // known bits. A K-only increase uses the same parent-local migration with
    // one successor per parent, not a serial whole-level repack.
    // Without a fresh value, field growth preserves every value width; the
    // caller's later full-hash refresh owns any resident precision increase.
    RegenerationCapacityResult PrepareLevelForActiveIncoming(
        uint32_t level_idx, uint64_t active_population_bound,
        uint32_t desired_keff, uint64_t* drain_hold_token,
        std::optional<uint16_t> fresh_output_value = std::nullopt);
    // Release only the exact compaction-owned migration returned above. The
    // epoch token prevents stale cleanup from releasing a later migration on
    // the same reusable physical level.
    bool ReleaseActiveIncomingMigration(uint32_t level_idx,
                                        uint64_t drain_hold_token);
    // A level cannot be destructively retired while it is the old side of a
    // published lazy widen. Once a source tier is claimed (and geometry
    // actions are frozen), finish any released migration before route
    // relocation begins. Returns false only while another compaction still
    // owns the migration.
    bool SettleReleasedMigrationForSource(uint32_t level_idx);


    // Start a replace epoch covering num_chunks chunks. Replace semantics must apply exactly
    // ONCE per chunk per merge: the body streams hashes in ~8M batches and each batch is
    // sorted by hash, so every batch spans every chunk -- replacing on each one would have
    // batch 2 wipe batch 1. The epoch bitmap makes the first batch to reach a chunk rebuild
    // it and every later batch merge into it. Bounded, per-config memory: one bit per chunk
    // (bsp25 = 32768 chunks = 4 KB), never per item.
    void BeginReplaceEpoch();
    // Jump an EMPTY (usually detached) spare slot straight to the given
    // geometry -- called at flip time so a fresh generation starts at its
    // sibling's settled widths instead of re-learning them (undersized fresh
    // slots alias-stormed at ~90% negative fp until the governor caught up).
    // No-op unless the slot is empty. Returns false if the freeze is busy
    // (caller retries next pass).
    bool ResizeEmptyLevel(uint32_t level_idx, uint8_t bsp, uint8_t la);

    // Generation-birth variant of ResizeEmptyLevel for a structurally empty
    // level that is recycled for a new run generation. It establishes the same
    // K contract (bsp + la) under the same empty-level invariants, but never
    // parks the caller behind unrelated route work:
    //   1. Nonempty / already-at-geometry are answered from the RCU snapshot
    //      with no freeze at all (nothing is mutated).
    //   2. The exclusive-freeze resize is TRIED once, exactly as
    //      ResizeEmptyLevel does.
    //   3. If that is refused because route sweeps hold the map-wide width
    //      freeze shared, or because shrinking/growing this level's slot count
    //      would move the slot base of a level whose lazy migration is in
    //      flight, and the recycled slot is NOT undersized (current bsp >=
    //      requested bsp), the birth is published encoding-only: the current
    //      bit-space power is kept and the lookahead is set so that
    //      bsp + la == requested K. No base moves, no storage is replaced and
    //      the level has no routes, so this publishes under the SHARED freeze
    //      and widen_mutex_ with the same safety profile as AddLevel.
    //   4. An undersized recycled slot still needs the exclusive resize; the
    //      caller keeps its documented retry loop for that case.
    // The encoding-only outcome is precisely the geometry the governor's own
    // lazy widen produces for this level once it fills; only the memory-
    // optimal split for the FIRST set is deferred to the governor.
    enum class EmptyLevelBirth : uint8_t {
        kNotEmpty = 0,       // level already carries routes; nothing to do
        kAlreadyThere = 1,   // geometry already matches
        kResized = 2,        // exclusive resize published (base may move)
        kEncodingOnly = 3,   // shared-freeze publish, slot count kept
        kFreezeBusy = 4,     // refused: exclusive freeze unavailable
        kMigrationBase = 5,  // refused: would move an in-flight migration
        kWritersInFlight = 6,// refused: a writer is registered on the level
        kRetirementRefs = 7, // refused: published source retirement pending
        kInvalid = 8,        // bad level index / geometry
    };
    static constexpr bool EmptyLevelBirthSettled(EmptyLevelBirth r) {
        return r == EmptyLevelBirth::kNotEmpty ||
               r == EmptyLevelBirth::kAlreadyThere ||
               r == EmptyLevelBirth::kResized ||
               r == EmptyLevelBirth::kEncodingOnly;
    }
    static const char* EmptyLevelBirthName(EmptyLevelBirth r);
    // wait_for_shared_freeze=false never blocks: a caller that holds its own
    // scheduler lock (the merge claim) gets kFreezeBusy instead of parking
    // behind an exclusive freeze holder, and retries on its next pass.
    EmptyLevelBirth BirthEmptyLevel(uint32_t level_idx, uint8_t bsp, uint8_t la,
                                    bool wait_for_shared_freeze = true);
    // Oldest published compaction-owned migration epoch, for diagnostics.
    // Scheduling and release use the exact per-level query below; 0 if none.
    uint64_t StagingMigrationOwner() const;
    // The same ownership snapshot, restricted to the level being migrated.
    // Other levels and a settled migration have no owner for this query.
    uint64_t StagingMigrationOwner(uint32_t level_idx) const;

    // Return the single nonzero integral K target shared by the map. Query FPR
    // is sized from the distinct-hash sketch, not physical version routes.
    // `n_projected` is used only at first birth, before any hash has been
    // witnessed; thereafter it remains useful for diagnostics while observed
    // distinct cardinality governs K. `consumed` adjusts those diagnostics for
    // a merge transition.
    uint32_t ContractKeffForLevel(uint32_t level_index, uint64_t n_projected,
                                  const std::vector<uint32_t>& consumed = {},
                                  bool diagnostics = true) const;
    // Choose the quotient width that minimizes resident routing bytes for a
    // physical-entry population while preserving one map-wide K.  The
    // candidate cost includes packed lookahead bits, allocated Chunk segments,
    // the per-chunk lock table, and allocator handles for at most one nonempty
    // buffer per nominal chunk (bounded by the physical-entry population).
    // Value/continuation bits are constant across candidates and therefore do
    // not affect the minimizing bsp. Allocator retention and block rounding
    // remain outside this model; it is not an exact prediction of process RSS.
    static uint8_t MemoryOptimalBitSpacePower(uint64_t physical_entries,
                                               uint32_t contract_keff);
    // Same cost minimization restricted to reachable quotient widths. The
    // structural 2^10-slot floor still applies; K is not reduced by this cap.
    static uint8_t MemoryOptimalBitSpacePower(uint64_t physical_entries,
                                               uint32_t contract_keff,
                                               uint32_t max_quotient_bits);
    // Resident bits one quotient slot costs in a densely populated map: its
    // share of a Chunk, its lock byte, and its allocator handle. Segment
    // rounding is ignored, which is exact once a level spans whole segments.
    // The allocator reports its own handle size (zero for direct malloc);
    // the runtime query only returns sizeof its handle entry, without
    // allocation.
    static inline const double kQuotientSlotCostBits =
        static_cast<double>((sizeof(Chunk) + 1u +
                             TrlEntriesHandleSlotBytes()) * 8u) /
        static_cast<double>(kTrlSlotsPerChunk);
    // Fill (physical entries per slot) at and beyond which one more quotient
    // bit always lowers resident bytes: it frees one packed lookahead bit per
    // entry and costs kQuotientSlotCostBits per slot of the doubled table.
    // This is the largest fill the dense-map minimizer keeps once a level
    // spans whole segments, and the capacity bound for sizing ahead of a
    // merge. Sparse maps can add fewer handles, never more than this bound.
    static inline const double kMemoryOptimalMaxFill = kQuotientSlotCostBits;
    // Continuous optimum of the same cost, C(f) = a/f + log2 f at
    // f = a * ln 2. Integer bsp keeps the dense-map
    // minimizer between kMemoryOptimalMaxFill / 2 and kMemoryOptimalMaxFill;
    // the governor's compaction-time hysteresis band is centred on this.
    static inline const double kMemoryOptimalFill =
        kQuotientSlotCostBits * 0.69314718055994530942;
    // Persist the population-derived K high-water mark across a geometric
    // layout publication/restart.  Physical tier birth must never advance this
    // value: K is a cardinality contract, not a tier-depth contract.  The
    // governor preserves the floor only after a level has naturally acquired
    // the population-justified width.
    void SetRegenerationKeffFloor(uint32_t keff);
    uint32_t GetRegenerationKeffFloor() const {
        return regeneration_keff_floor_.load(std::memory_order_relaxed);
    }
    // K carried by the last physical level in the authoritative layout-log
    // record before replay derives a new in-memory geometry. Used only to
    // recover a crash between durable AddLevel and layout.meta publication.
    uint32_t GetDurableTailLevelKeff() const {
        return durable_tail_level_keff_;
    }
    // A single current recovery record, bounded by live level count. Does not
    // advance the source journal or reserve routing capacity.
    std::vector<uint8_t> CaptureLayoutRecord();
    // Set a level's field width so bsp+lookahead equals an already-computed
    // contract K.  Used by stable-value bottom commits after exact output count
    // is known; geometry is then re-witnessed from the output hash stream.
    void SetLevelEffectiveK(uint32_t level_index, uint32_t keff);

    // Merge-transition marking (see contract_zero_mask_/action_freeze_mask_).
    // zero_levels: pending outputs whose counts are transient input copies.
    // freeze_levels: all in-transition levels (inputs + output). Bits are
    // OR'd on mark and cleared on unmark; callers pair them exactly
    // (unclaim runs on every merge exit path).
    void MarkMergeTransition(const std::vector<uint32_t>& zero_levels,
                             const std::vector<uint32_t>& freeze_levels);
    void UnmarkMergeTransition(const std::vector<uint32_t>& zero_levels,
                               const std::vector<uint32_t>& freeze_levels);
    // Empty every chunk of the slot (O(chunks), free-under-lock): the
    // merge's whole-tier consumption makes per-entry removal unnecessary.
    void ResetLevelSlot(uint32_t level_idx);
    // Detach an EMPTY slot's fully-owned segments (skeleton to zero); waits
    // one grace period before freeing. No-op if the slot has entries.
    void ReleaseLevelSegments(uint32_t level_idx);
    // Reclaim fully empty, fully level-owned segments while a retiring level is
    // only partially drained. Lazy allocation prevents empty segments at birth;
    // exact retirement can create them later, before the whole level reaches zero.
    // Returns the number detached. Boundary segments shared with another level
    // remain attached.
    size_t ReleaseEmptySegmentsInLevel(uint32_t level_idx);

    // Detach every level that currently holds zero entries. ReleaseLevelSegments already
    // does this per level and is already called after a merge consumes one, but MEASURED
    // 2026-08-02: rebuilds outnumber releases 104:20, and every rebuild re-materialises the
    // whole skeleton through AllocChunkSegs ("NOTE this re-attaches the skeleton in the new
    // layout", trl_map.cpp), so detached spares come straight back. Sweeping after a rebuild
    // is what makes the release stick. Gated by AXIOM_TRLMAP_LAZY_SEGS so the default is
    // byte-identical to today.
    void ReleaseEmptyLevelSegments();
    static bool LazySegmentsEnabled();
    // Widen a level's value field (K_t re-graded upward as the tree deepened). Repacks the
    // level's entries at the new width via the relad migration path; the stored value is
    // unchanged. Only ever widens.
    // Widen a level's value SPACE to k_new routable values, moving valueMax and valueBits
    // together (the field must name every value in the span). Repacks entries via the
    // relad path; the stored value is unchanged. Only ever widens.
    bool WidenLevelValueSpace(size_t level_index, uint32_t k_new);

    // Replenish the lookahead width for a freshly created bucket (run) ID.
    // Contract: the caller guarantees no live TRLMap entries carry `value`
    // (true at bucket allocation time — compaction removes a retiring
    // bucket's entries before its ID is released for reuse). Publishes a
    // successor layout snapshot with width_of[value] restored to the full
    // field width; this is the regeneration step that pays down widen debt
    // and re-enables widening once all live values are replenished.
    void NotifyBucketCreated(uint16_t value);
    void NotifyBucketCreatedCapped(uint16_t value, uint32_t max_known_bits,
                                   bool count_replenishment = true);

    // Retrieve the packed hash vector for the given sstable_id and remove its entry.
    // Returns the vector of hashes (8 bytes each, little-endian). Empty if not found.
    MmapLargeVector<uint8_t> TakeSstableSegment(const std::string& sstable_id);

    void DumpChunk(uint64_t chunkIdx);

    // Introspection: retrieve computed per-level boundaries and packing parameters.
    // Intended for debugging/tests; not performance-critical.
    std::vector<LevelLayout> GetLevelLayout() const;

    // Inspect continuation-bit distribution for one chunk.
    // This is intended for diagnostics/tests and is not optimized for production use.
    ChunkContinuationStats GetChunkContinuationStats(uint64_t chunkIdx);

    // Inspect continuation-bit distribution for all chunks.
    std::vector<ChunkContinuationStats> GetAllChunksContinuationStats();

    // For testing/diagnostics: return entry indices i where continuation_bit equals
    // contIsOne (true => continuation=1, false => continuation=0) for a given chunk.
    // The returned indices are in increasing order.
    std::vector<uint32_t> GetChunkContinuationPositions(uint64_t chunkIdx, bool contIsOne);

    // Chunk serialization. Format: [header:13][bitmap: kTrlChunkBitmapBytes][payload].
    size_t GetSerializedChunkSize(uint64_t chunkIdx);
    size_t SerializeChunk(uint64_t chunkIdx, uint8_t* out, size_t outCapacity);
    bool DeserializeChunk(uint64_t chunkIdx, const uint8_t* data, size_t dataLen);

    size_t GetL0LogBufferSize() const { return l0_log_buffer_.size(); }

    // Flush the L0 log buffer to the given fd.
    // If acquireSlot is true, acquires/releases a writer slot around the write.
    bool FlushL0LogBuffer(int fd, bool acquireSlot = true);

    // Ensure an L0 log file is open. Opens one using the current persistence
    // sequence if none is active. Returns the fd, or -1 on failure.
    int EnsureL0LogFile();

    // Close the current L0 log file (if open).
    void CloseL0LogFile();

    // Create a new checkpoint file and write the 21-byte header.
    // Returns the fd, or -1 on failure. Stores fd/path internally.
    int CreateCheckpointFile();

    // Close the current checkpoint file (if open).
    void CloseCheckpointFile();

    // Run one full checkpoint: iterate all chunks in batches of k, serializing
    // each batch to the checkpoint file. Coordinates with writer slots and L0 flush.
    // chunks_per_batch: how many chunks per batch (1–256, default 1).
    void RunCheckpoint(uint32_t chunks_per_batch = 1);

    // Recover TRLMap state from durable per-SST .trl witnesses at database
    // startup.  Compaction never calls this: it re-witnesses streamed keys and
    // emits replacement sidecars directly.  Recovery is fail-closed; the
    // database may route authoritatively only when this and live-SST coverage
    // both succeed.
    bool Replay();
    bool ReplaySucceeded() const { return replay_ok_; }

    // Start/stop the background checkpoint worker thread.
    void StartCheckpointWorker();
    void StopCheckpointWorker();

    // Relaxed counter per level: total packed entries in that level's chunks. Updated on Put
    // insert, RemoveOneEntryAt, and Compact. Resized to zero when layout is rebuilt.
    uint64_t GetLevelPackedEntryCount(size_t level_index) const;
    // Approximate number of DISTINCT 64-bit key hashes ever routed by this
    // map. A key may have several physical version-routes, but those copies
    // share one fingerprint and therefore contribute once to negative-query
    // hit probability. Used for the query-FPR K contract; physical route
    // counts remain the denominator for memory and mean-candidate reporting.
    uint64_t GetDistinctHashEstimate() const;

    // Diagnostic: sum of allocator block bytes across all chunks — the exact
    // bytes currently allocated for entry buffers. Reads are
    // unlocked/relaxed, so the value is approximate under concurrent writes;
    // exact when the map is quiescent.
    uint64_t GetTotalEntriesCapacityBytes() const;

    // Exact resident-memory ledger. Every prior estimate disagreed with the
    // others: benches summed NOMINAL level chunk ranges (counting DETACHED
    // spare halves whose segments are freed -- the bottom spare alone is
    // ~2.5 b/e of phantom at 100M) with struct sizes of 176B here and 145B
    // there, and buffer bytes were capacity without a used figure. One
    // walk, attached-only, used-vs-capacity split; both benches print from
    // this and nothing else.
    struct MemoryBreakdown {
        struct Level {
            uint64_t nominal_chunks = 0;   // level's full chunk range
            uint64_t attached_chunks = 0;  // chunks whose segment is allocated
            uint64_t entries = 0;
            uint64_t used_entry_bytes = 0; // entries * bitsPerEntry / 8
            uint64_t cap_entry_bytes = 0;  // allocated buffer capacity
            uint64_t table_bytes = 0;      // attached chunk structs
            uint64_t empty_table_bytes = 0;// attached chunk structs with no entries
            bool retiring = false;         // merge will reset/relabel this generation
        };
        std::vector<Level> levels;
        uint64_t attached_segs = 0;
        uint64_t table_bytes = 0;      // attached chunks * sizeof(Chunk)
        uint64_t main_table_bytes = 0;
        uint64_t staging_table_bytes = 0;  // migration's second skeleton
        uint64_t empty_table_bytes = 0;    // attached but entry-empty chunk structs
        uint64_t seg_slack_bytes = 0;  // allocated seg space beyond attached walk
        uint64_t lock_bytes = 0;       // flat lock bitmap (1 B / nominal chunk)
        uint64_t buffer_cap_bytes = 0;
        uint64_t buffer_used_bytes = 0;
        uint64_t entries = 0;
        uint64_t live_entries = 0;
        uint64_t live_buffer_cap_bytes = 0;
        uint64_t live_buffer_used_bytes = 0;
        uint64_t staging_entries = 0;
        uint64_t staging_buffer_cap_bytes = 0;
        uint64_t staging_buffer_used_bytes = 0;
        // Physical source routes that coexist with already-created replacement
        // routes and are awaiting a published seal frontier.  These bytes stay
        // in the numerator but the entries must not inflate memory's denominator.
        uint64_t duplicate_entries = 0;
        // Storage owned by source generations that an in-flight merge will
        // retire at commit. Unlike duplicate_entries, this includes routes
        // not yet copied: it is a lifecycle/coexistence region, not a logical
        // denominator correction. The table component is the chunk-skeleton
        // duplication that disappears when the source level is reset.
        uint64_t retiring_entries = 0;
        uint64_t retiring_buffer_cap_bytes = 0;
        uint64_t retiring_buffer_used_bytes = 0;
        uint64_t retiring_table_bytes = 0;
        uint64_t retiring_empty_table_bytes = 0;
        // WOULD LAZY MATERIALIZATION PAY, AND HOW OFTEN WOULD IT FIRE?
        // AllocChunkSegs currently allocates EVERY segment eagerly, for the initial layout
        // and for every migration staging table, so a governor resize on any level
        // re-materializes the skeleton of every level -- including spares that
        // ReleaseLevelSegments had just detached ("NOTE this re-attaches the skeleton in the
        // new layout -- a transient", trl_map.cpp:2986).
        //   useful_segs   = attached segments holding >= 1 non-empty chunk. The gap to
        //                   attached_segs is what lazy materialization would not allocate.
        //   seg_allocs    = segments malloc'd over the run (eager cost today).
        //   seg_frees     = segments freed by ReleaseLevelSegments (each one is a future
        //                   attach if that slot is written again -- the churn rate that
        //                   decides whether EnsureSegment lands on the write path).
        //   layout_rebuilds / release_calls / release_skipped(non-empty) give the rates.
        uint64_t useful_segs = 0;
        uint64_t seg_bytes = 0;   // sizeof(Chunk) * kChunksPerSeg
        // Physically charged topology footprint. `table_bytes` and
        // `seg_slack_bytes` above describe the requested Chunk objects. Chunk
        // segments are direct named mappings; the directory, locks, and
        // migration authority remain malloc allocations and include their
        // allocator-side footprints.
        uint64_t chunk_segment_requested_bytes = 0;
        uint64_t chunk_segment_allocation_bytes = 0;
        uint64_t chunk_segment_allocator_overhead_bytes = 0;
        uint64_t chunk_directory_requested_bytes = 0;
        uint64_t chunk_directory_allocation_bytes = 0;
        uint64_t chunk_directory_allocator_overhead_bytes = 0;
        uint64_t lock_allocation_bytes = 0;
        uint64_t lock_allocator_overhead_bytes = 0;
        uint64_t migration_authority_requested_bytes = 0;
        uint64_t migration_authority_allocation_bytes = 0;
        uint64_t migration_authority_allocator_overhead_bytes = 0;
        uint64_t migration_retirement_requested_bytes = 0;
        uint64_t migration_retirement_allocation_bytes = 0;
        uint64_t migration_retirement_allocator_overhead_bytes = 0;
        uint64_t migration_old_segments_detached = 0;
        uint64_t migration_old_segment_bytes_detached = 0;
        uint64_t topology_malloc_allocation_bytes = 0;
        uint64_t topology_allocation_bytes = 0;
        uint64_t seg_allocs = 0;
        uint64_t seg_frees = 0;
        uint64_t layout_rebuilds = 0;
        uint64_t release_calls = 0;
        uint64_t release_skipped = 0;
        // True while a migration was in flight during the walk. When set, the
        // aggregates above INCLUDE the staging side (see GetMemoryBreakdown);
        // per-sample consumers should carry this flag so a reader can tell a
        // dual-skeleton instant from settled state.
        bool migrating = false;
        // Chunks the migration flipped WHILE the walk ran. Zero means the
        // sample is exact (old and staging sums are disjoint); nonzero bounds
        // a possible DOUBLE COUNT of the flipped chunks -- MEASURED, a peak
        // sample with a hot flip read 655.7M entries against ~409M real. Treat
        // nonzero-dirty samples as upper bounds, not readings.
        uint64_t mig_flips_walk = 0;
        // Last completed cold lazy-widen drain. Unlike migrating storage
        // above, these are admission-control diagnostics: peak is the sum of
        // concurrently reserved successor payload + split workspace.
        uint64_t lazy_widen_drain_limit_bytes = 0;
        uint64_t lazy_widen_drain_peak_bytes = 0;
        uint64_t lazy_widen_drain_max_parent_bytes = 0;
        uint64_t lazy_widen_drain_deferrals = 0;
    };
    MemoryBreakdown GetMemoryBreakdown() const;
    void AdjustTransientDuplicateEntries(int64_t delta);
    void AdjustRetiringLevel(uint32_t level_idx, int delta);

    // Sum of entry-buffer allocator block bytes for one level (main layout only).
    uint64_t GetLevelEntriesCapacityBytes(size_t level_index) const;

    // Current registry lookahead width for a value (255 if unrouted). Used
    // by debt-priority compaction ordering: the most-indebted (lowest-width)
    // buckets retire first, compressing width-repayment latency.
    uint8_t GetValueWidth(uint16_t value) const;

    // Public accessor for the routing hash of a key (forensics/tests).
    uint64_t HashOfKey(const uint8_t* key, size_t keyLen) const;

    // Single background thread: each poll period, scans levels in order (one level at a time).
    // Widen when load exceeds widen_load_threshold (see below). At most one migration per level.
    //
    // Threshold semantics (same parameter, two ranges):
    //   - If widen_load_threshold <= 1.0 (legacy): widen when
    //       (packed_entries / chunkCount) > widen_load_threshold * kTrlSlotsPerChunk
    //     i.e. average packed entries per bitmap slot > threshold (e.g. 0.6).
    //   - If widen_load_threshold > 1.0: widen when average logical packed bits per bitmap slot
    //       (packed_entries * bitsPerEntry) / (chunkCount * kTrlSlotsPerChunk) > threshold
    //     typical values ~6–8 (scales with bitsPerEntry as layout narrows).
    // Idempotent: stops any existing worker before starting. StopLevelLoadWorkers in destructor.
    // terminal_failure runs after operation-local owners unwind, outside the
    // context locks, to wake the embedding owner's waiters. It must not throw;
    // its captured owner must remain alive until StopLevelLoadWorkers joins.
    void StartLevelLoadWorkers(double widen_load_threshold, std::chrono::milliseconds poll_period,
                               double narrow_fill_threshold = 0.0,
                               double governor_fpr = 0.0,
                               std::function<bool()> compaction_ok = nullptr,
                               std::function<void()> terminal_failure = nullptr);
    void StopLevelLoadWorkers();
    // Use the database-wide route pool for cold-parent migration tails. The
    // owner must outlive this map and stop this map's load worker before
    // destroying the pool. A null pipeline retains the serial embedder path.
    void SetMigrationRoutePipeline(CompactionRoutePipeline* pipeline) {
        migration_route_pipeline_.store(pipeline, std::memory_order_release);
    }

    // Governor convergence signal: true iff the last governor pass found every
    // level at its (bsp, la) target. Drains wait on this (in addition to
    // compaction quiescence) so a run never freezes a half-converged layout.
    bool GovernorSettled() const { return governor_settled_.load(std::memory_order_relaxed); }
    // Number of governor lookahead-field migrations deferred because a route
    // sweep owned the shared width freeze. A deferral is expected under route
    // load and is retried by the next governor poll; it must never queue an
    // exclusive waiter that convoys later route sweeps.
    uint64_t GovernorRelaDeferrals() const {
        return governor_rela_deferrals_.load(std::memory_order_relaxed);
    }
    // Number of full background-geometry passes deferred because at least one
    // compaction transition was active anywhere in the map. Geometry rebuilds
    // take the map-wide width freeze, so even an unrelated level would collide
    // with route sweeps belonging to that transition.
    uint64_t GovernorTransitionDeferrals() const {
        return governor_transition_deferrals_.load(std::memory_order_relaxed);
    }

    // Drain forensics: per level, slot fill (entries / 2^bsp) and the width
    // registry histogram summary. Fill >> target means widening is blocked
    // (regen debt); width-0 values match every probe of their slot run —
    // together these are the wasted-probe amplifiers. Format:
    //   "L1 bsp19 fill=14.92 w0=3 wmin=0 wmax=9"  (w0 = values at width 0)
    std::string DrainDiagString() const;

    // True while a level widen is prepared or running: pending holds target LevelConfig (next bsp/lb).
    bool LevelHasPendingShift(size_t level_index) const;

    // Persistence sequence: monotonically increasing counter used to order
    // checkpoint batches and log files. Incremented by the checkpoint process.
    uint64_t GetPersistenceSequence() const;
    void SetPersistenceSequence(uint64_t seq);
    void IncrementPersistenceSequence();

    // Writer-slot semaphore: counting semaphore with persistenceWriterCount slots.
    // Flush/compaction each acquire one slot before writing. Checkpoint acquires
    // all slots to get exclusive access (no concurrent writers during a batch).
    void AcquireWriterSlot();
    void ReleaseWriterSlot();
    void AcquireAllWriterSlots();
    void ReleaseAllWriterSlots();

    static uint64_t ChunkIndex(uint64_t hash);
    static uint64_t BitOffset(uint64_t hash);

    // Model of total in-memory bits for a multi-level layout (not exact RSS):
    // per level i: 2^bsp_i (slot bitmap) + 2^(bsp_i-2) (chunk pointer/metadata approx.)
    //   + numEntries_i * (lookaheadBits_i + valueBits_i + 1). Lock arrays excluded.
    // numEntriesPerLevel[i] = total packed entries in that level (sum of chunk counts).
    // Throws std::invalid_argument if vector sizes differ.
    static uint64_t EstimateMultiLevelTotalBits(const std::vector<LevelConfig>& levels,
                                                const std::vector<uint64_t>& numEntriesPerLevel);

    // Loads the same multi-level JSON as --levels-json (weights + levels[]), splits
    // total_elements across levels by weight ratios (largest-remainder, sums exactly),
    // then returns EstimateMultiLevelTotalBits. Throws std::invalid_argument if the file
    // cannot be read or parsed or weights are invalid.
    static uint64_t EstimateMultiLevelTotalBitsFromLevelsJson(const std::string& levels_json_path,
                                                             uint64_t total_elements);

    static MultiLevelChunkLoadEstimate EstimateMultiLevelChunkLoad(
        const std::vector<LevelConfig>& levels,
        const std::vector<uint64_t>& numEntriesPerLevel);

    static MultiLevelChunkLoadEstimate EstimateMultiLevelChunkLoadFromLevelsJson(
        const std::string& levels_json_path,
        uint64_t total_elements);

private:
    DiagnosticOwner diagnostics_;
    // Borrowed, immutable owner. Must outlive this map and all joined workers.
    // Database declares its context before the map; standalone callers may
    // leave it null for typed failures with the map's own diagnostic sink.
    IoRetryContext* const io_retry_owner_;
    [[noreturn]] void FailReadInvariant(const char* site) const;
    template<class Formatter>
    void LogDiagnostic(LogLevel level, std::string_view component, Formatter&& format) const noexcept {
        diagnostics_.Log(level, component, std::forward<Formatter>(format));
    }
    uint64_t lookaheadConsumed_;

    // Multi-level directory (level segmentation).
    // levels_[i] owns slots [baseSlot, baseSlot + (1<<bitSpacePower)).
    struct MigrationState;
    struct LevelStorage {
        Chunk** chunk_segs = nullptr;
        size_t num_segs = 0;
        std::atomic<uint8_t>* lock_bitmap = nullptr;
        size_t num_chunks = 0;
        std::mutex migration_drain_mutex;
        ~LevelStorage();
    };
    struct LevelState {
        // RCU owns this pointer through the layout. Only this physical level
        // participates; another level may publish or finish independently.
        MigrationState* migration = nullptr;
        LevelConfig cfg;
        uint64_t baseSlot = 0;
        uint64_t slotCount = 0;      // == 1<<cfg.bitSpacePower
        uint64_t baseChunk = 0;      // baseSlot / kTrlSlotsPerChunk
        uint64_t chunkCount = 0;     // slotCount / kTrlSlotsPerChunk
        uint32_t bitsPerEntry = 0;   // == 1 + cfg.lookaheadBits + cfg.valueBits
        // Null for legacy/global storage. Geometry successors install a
        // level-local store here, indexed from zero, so unrelated levels can
        // retain their existing physical storage across a reshape.
        std::shared_ptr<LevelStorage> storage;
        std::vector<uint64_t> continuationBitMask;
        // Per-value lookahead width registry (docs/trlmap_lookahead_registry.md):
        // value_widths[v - cfg.valueMin] = number of VALID lookahead bits for
        // entries carrying value v (runs are immutable, so width is uniform per
        // value). Entries normally occupy the high-order valid portion of the
        // lookahead field. During a live widen, however, the promoted routing
        // bit is removed and the old generation is the low-order remainder of
        // the new query lookahead. Lives inside the RCU
        // snapshot; mutations only via snapshot publication (widen decrements
        // the widened level's widths; run creation replenishes to full width).
        std::vector<uint8_t> value_widths;
        // IN-PLACE GENERATION FLIP: alternate valid width live in this level, or 0 when the
        // level is not mid-transition. A merge that keeps its resident entries in place has
        // TWO generations live at once -- old entries at their widen-shortened width, and
        // re-witnessed entries written at full width from the real hash. Width is a function
        // of the VALUE (section 2 of docs/trlmap_lookahead_registry.md), so one value cannot
        // carry two widths; instead the lookahead compare accepts EITHER. That is a superset
        // test: no false negatives, so no reader ever misses, at the cost of extra false
        // positives only until the merge finishes and every entry is at full width -- then
    };

    // One per physical input, replacing the existing uint32_t level vector
    // without increasing the published-relocation scratch reservation.
    struct PublishedSourceEncoding {
        uint16_t level = 0;
        uint8_t width = 0;
    };
    static_assert(sizeof(PublishedSourceEncoding) == sizeof(uint32_t),
                  "published source metadata must retain its existing bound");
    static uint8_t PublishedSourceWidth(const LevelState& level, uint16_t value,
                                        const DiagnosticContext& diagnostics);

    // Lookahead match honouring a live transition. w is the value's registry width; wAlt is
    // the level's alternate width. Never narrows the match set, so it cannot
    // introduce a miss.
    static inline bool LaMatches(uint64_t entry_la, uint64_t q, uint8_t laBits,
                                 uint8_t w, uint8_t wAlt, bool wAltActive) {
        if (entry_la == (q >> (laBits - w))) return true;
        if (!wAltActive || wAlt == w || wAlt > laBits) return false;
        if (wAlt == 0) return entry_la == 0;
        const uint64_t low_mask = (uint64_t{1} << wAlt) - 1;
        // A bsp widen promotes the old MSB into routing and leaves the low
        // remainder; a lookahead-only growth leaves the old high prefix.
        // Accept both only for the bounded transition window. The generation
        // sweep rewrites every entry at full width before alt_width is cleared.
        return entry_la == (q & low_mask) ||
               entry_la == (q >> (laBits - wAlt));
    }
    // ─── RCU-published layout snapshot ──────────────────────────────────────
    // The mutable routing geometry and any in-flight migration state live
    // behind a single immutable heap
    // snapshot published via userspace-RCU (urcu-memb flavor).
    //
    // Readers (Get/Put/Compact/serialize/diagnostics): enter a read-side
    // critical section, rcu_dereference(layout_) ONCE, then route, bounds-check,
    // lock chunks, and operate exclusively through that snapshot. The snapshot
    // never mutates (only MigrationState::old_chunk_valid elements flip 1→0,
    // under the corresponding chunk lock), so a reader's view is always
    // self-consistent — no retry loops, no visibility mutex.
    //
    // Writer (WidenLevelBitspace, serialized by widen_mutex_): builds the
    // successor snapshot off to the side, publishes it with rcu_assign_pointer,
    // waits one grace period (synchronize_rcu), and only then frees storage
    // that the retired snapshot references. Each level owns a reference-counted
    // physical store; unchanged levels share that store across snapshots, while
    // only the level whose geometry changes receives a successor store.
    // ─── Segmented chunk table (#43) ────────────────────────────────────────
    // Each level's physical store is a page table of fixed 4096-chunk segments.
    // Global chunk indices remain the logical routing namespace; ChunkAt()
    // resolves them to a level-local index. Segments attach lazily when enabled.
    static constexpr unsigned kChunkSegLog2 = 12;
    static constexpr size_t kChunksPerSeg = size_t{1} << kChunkSegLog2;
    struct MigrationState {
        std::vector<LevelState> staging_levels;
        size_t num_staging_chunks = 0;
        // Authority bytes use level-local indices. Every snapshot resolves
        // its own logical base before indexing; unrelated completion may rebase
        // this level without changing its physical storage or authority.
        std::atomic<uint8_t>* old_chunk_valid = nullptr;
        uint64_t old_chunk_base = 0;
        size_t old_num_chunks = 0;
        // One small countdown per old 4096-chunk segment. A parent decrements
        // its segment only after its payload is cleared and its chunk lock is
        // released. Zero therefore means the directory pointer can be
        // detached; an RCU grace period then makes the segment safe to unmap
        // while the rest of the migration continues.
        std::atomic<uint16_t>* old_segment_remaining = nullptr;
        size_t old_num_segments = 0;
        std::shared_ptr<LevelStorage> old_storage;
        std::atomic<uint64_t> old_segments_detached{0};
        // Widen-only, level-local descending authority frontier. Parents with
        // local index <= frontier remain authoritative; parents above it have
        // published their eager one-bit children and retired their buffers. -1 means the
        // widened level is fully migrated. old_chunk_valid remains the general
        // redirect mechanism for narrow/rela and for lock-then-recheck.
        std::atomic<int64_t> widen_frontier{-1};
        uint64_t widen_old_base_chunk = 0;
        uint64_t widen_old_chunk_count = 0;
        // A quotient widen may remain published while foreground/compaction
        // route work migrates parents on first touch.  The existing authority
        // byte and old-parent lock are the complete state machine: authority
        // remains 1 while the lock owner splits, then release-flips to 0 only
        // after all successor children are complete. No per-entry or second per-chunk
        // state is required.  The historical name is retained because it is
        // also the permission bit used by every redirect-aware route path.
        bool lazy_regeneration_widen = false;
        // The same published authority protocol also owns a one-bit narrow.
        // Its migration unit is two old parents and one successor child.
        bool lazy_narrow = false;
        // Demand and background pair merges share the existing migration
        // allowance. Reserve from the exact counts while both parents are
        // locked, so intervening route inserts cannot invalidate the charge.
        uint64_t transient_credit_limit = 0;
        std::atomic<uint64_t> transient_credit_live{0};
        std::atomic<uint64_t> transient_credit_peak{0};
        std::atomic<uint64_t> transient_credit_max_parent{0};
        std::atomic<uint64_t> transient_credit_deferrals{0};
        // Protected by the old physical store's migration_drain_mutex. A
        // background wave advances this local cursor and retries busy parents
        // on a later pass; it never reserves every level's drain ownership.
        uint64_t background_next_parent = 0;
        // True only when the lazy widen belongs to a stable-bottom full-hash
        // refresh. Ordinary governor widens preserve K and do not open an
        // alternate-width epoch.
        bool full_hash_regeneration = false;
        uint32_t modified_level = UINT32_MAX;
        // A compaction-created ordinary widen is demand-driven by that exact
        // compaction until it releases this hold. The background worker may
        // then drain cold parents. Ownership is independent of global merge
        // masks, so unrelated transitions cannot suppress or release it.
        std::atomic<bool> background_drain_held{false};
        uint64_t ownership_epoch = 0;
        std::atomic<uint64_t> demand_flips{0};
        std::atomic<uint64_t> demand_split_ns{0};
        // Chunks flipped old->staging so far. Diagnostic only: the memory walk
        // reads it before and after; a delta means the walk raced the copy and
        // may have counted the moved chunks on BOTH sides (walk order is old
        // then staging). The overcount is bounded by delta * entries/chunk.
        std::atomic<uint64_t> flips{0};
    };
    struct Layout {
        std::vector<LevelState> levels;
        size_t num_chunks = 0;
        uint64_t bit_space_size = 0;
    };
    // Replaces `result` with the routes; reuses its capacity, so a batch
    // caller that keeps its vectors allocates nothing under a chunk lock.
    template<class Candidates>
    void GetByHashInLayoutInto(const Layout& layout, uint64_t hash, uint32_t only_level,
                               Candidates& result);
    struct FlushBatchSectionStats {
        uint64_t dense_chunks = 0;
        uint64_t dense_records = 0;
        uint64_t budget_refused_records = 0;
        uint64_t legacy_deferred_records = 0;
        uint64_t max_replacement_bytes = 0;
        uint64_t max_credit_bytes = 0;
    };
    static_assert(sizeof(FlushBatchSectionStats) == 6u * sizeof(uint64_t),
                  "flush section diagnostics must remain fixed scalar state");
    void PutHashBatchDirectImpl(uint64_t* hashes, size_t n, uint16_t value,
                               const std::string& sstable_id, bool replace,
                               bool append_to_run, bool presorted, bool width_frozen,
                               bool observe_cardinality, bool observe_duplication);
    void PutHashBatchSectionImpl(uint64_t* hashes, size_t n, uint16_t value,
                                bool replace, bool append_to_run,
                                bool width_frozen, FlushBatchSectionStats* stats);
    friend struct TRLMapFlushLazyBatchTestAccess;
    friend struct TRLMapInPlaceInsertTestAccess;
    friend struct TRLMapPackedRetireTestAccess;
    friend struct TRLMapValueVisibilityTestAccess;
    friend struct TRLMapReadFailureTestAccess;
    friend struct TRLMapNarrowMigrationTestAccess;
    friend struct TRLMapDisjointMigrationTestAccess;
    friend struct TRLMapMigrationConcurrencyTestAccess;
    friend struct ShutdownTestPeer;
    static inline MigrationState* MigrationForLevel(const Layout& lay, size_t li) {
        return li < lay.levels.size() ? lay.levels[li].migration : nullptr;
    }
    static inline bool HasMigrations(const Layout& lay) {
        for (const auto& level : lay.levels)
            if (level.migration != nullptr) return true;
        return false;
    }
    static inline bool HasEagerMigrations(const Layout& lay) {
        for (const auto& level : lay.levels)
            if (level.migration != nullptr && !level.migration->lazy_regeneration_widen)
                return true;
        return false;
    }
    static inline bool MigrationTracks(const LevelState& old,
                                      const MigrationState* mig, uint64_t cidx) {
        return mig != nullptr && cidx >= old.baseChunk &&
               cidx - old.baseChunk < mig->old_num_chunks;
    }
    static inline bool MigrationTracks(const Layout& lay,
                                      const MigrationState* mig, uint64_t cidx) {
        return mig != nullptr && mig->modified_level < lay.levels.size() &&
               MigrationTracks(lay.levels[mig->modified_level], mig, cidx);
    }
    static inline uint8_t MigrationAuthority(const LevelState& old,
                                            const MigrationState* mig, uint64_t cidx) {
        return mig->old_chunk_valid[cidx - old.baseChunk].load(std::memory_order_acquire);
    }
    static inline uint8_t MigrationAuthority(const Layout& lay,
                                            const MigrationState* mig, uint64_t cidx) {
        return MigrationAuthority(lay.levels[mig->modified_level], mig, cidx);
    }
    static inline void RetireMigrationChunk(const Layout& lay, MigrationState* mig,
                                           uint64_t cidx) {
        mig->old_chunk_valid[cidx - lay.levels[mig->modified_level].baseChunk].store(
            0, std::memory_order_release);
    }
    static inline Chunk* LoadChunkSegment(Chunk** segs, uint64_t seg_idx) {
        return __atomic_load_n(&segs[seg_idx], __ATOMIC_ACQUIRE);
    }
    static inline void StoreChunkSegment(Chunk** segs, uint64_t seg_idx, Chunk* seg) {
        __atomic_store_n(&segs[seg_idx], seg, __ATOMIC_RELEASE);
    }
    // RCU readers must retain THIS pointer for the whole access.  A separate
    // attached-check followed by SegAt() is a check/reload race: reclamation
    // may publish null between the two loads.  The old segment remains alive
    // through the RCU grace period, but only this retained pointer can reach it.
    static inline Chunk* LoadChunkAt(Chunk** segs, uint64_t cidx) {
        Chunk* seg = LoadChunkSegment(segs, cidx >> kChunkSegLog2);
        return seg == nullptr
            ? nullptr
            : &seg[cidx & (kChunksPerSeg - 1)];
    }
    static inline Chunk& SegAt(Chunk** segs, uint64_t cidx) {
        return *LoadChunkAt(segs, cidx);
    }
    static inline uint32_t LevelForChunkIdxStatic(
        const std::vector<LevelState>& levels, uint64_t cidx) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); ++i) {
            const LevelState& lv = levels[i];
            if (cidx >= lv.baseChunk && cidx < lv.baseChunk + lv.chunkCount) return i;
        }
        return static_cast<uint32_t>(levels.size() - 1);
    }
    static inline Chunk& ChunkAt(const Layout& lay, uint64_t cidx) {
        const uint32_t li = LevelForChunkIdxStatic(lay.levels, cidx);
        const LevelState& lv = lay.levels[li];
        return SegAt(lv.storage->chunk_segs, cidx - lv.baseChunk);
    }
    static inline Chunk* LoadLayoutChunk(const Layout& lay, uint64_t cidx) {
        const uint32_t li = LevelForChunkIdxStatic(lay.levels, cidx);
        const LevelState& lv = lay.levels[li];
        return LoadChunkAt(lv.storage->chunk_segs, cidx - lv.baseChunk);
    }
    static inline Chunk& StagingChunkAt(const MigrationState& mig, uint64_t cidx) {
        const uint32_t li = LevelForChunkIdxStatic(mig.staging_levels, cidx);
        const LevelState& lv = mig.staging_levels[li];
        return SegAt(lv.storage->chunk_segs, cidx - lv.baseChunk);
    }
    static inline Chunk* LoadStagingChunk(const MigrationState& mig, uint64_t cidx) {
        const uint32_t li = LevelForChunkIdxStatic(mig.staging_levels, cidx);
        const LevelState& lv = mig.staging_levels[li];
        return LoadChunkAt(lv.storage->chunk_segs, cidx - lv.baseChunk);
    }
    // Allocate a segment table for num_chunks chunks. Rounds storage up to whole segments;
    // the padding chunks past num_chunks are never indexed.
    //
    // With AXIOM_TRLMAP_LAZY_SEGS this allocates the PAGE TABLE ONLY and leaves every
    // segment null for the write path to attach. Eager allocation materialises a merge
    // destination at full width before a single route arrives -- MEASURED, a newborn L5 at
    // bsp28 is 64 segments / 37.7 MB at fill 0.06 while its L4 source sits at 0.65 -- and
    // that is the whole of the remaining peak bits/entry.
    static Chunk** AllocChunkSegs(size_t num_chunks, size_t* num_segs_out);
    static Chunk* AllocChunkSegment();
    static void FreeChunkSegment(Chunk* segment) noexcept;

    // Attach a chunk segment on demand, returning it (null only on allocation failure).
    // Fast path is a single acquire load. See seg_attach_mutex_ for why the allocating path
    // does NOT take widen_mutex_, and for the lock order.
    // Shared precondition test for RelabelLevelValue / CanRelabelLevelValue. Keeping it in
    // one place is load-bearing: the merge body skips inserting the resident keys on the
    // strength of the predicate, so if the two could disagree those routes would be lost.
    // sibling_out receives the level currently owning new_value (-1 = nobody).
    static bool RelabelPreconditionsOk(const std::vector<LevelState>& levels,
                                       uint32_t level_idx, uint16_t new_value,
                                       const std::atomic<uint64_t>* packed_counts,
                                       size_t packed_len,
                                       const std::atomic<uint32_t>* writers,
                                       int* sibling_out);
    // Returns true if THIS call claimed the chunk (i.e. it had not been replaced yet in
    // this epoch). Atomic: the rebuild runs 4-way parallel across hash quadrants.
    bool ClaimChunkForReplace(uint64_t cidx);
    std::unique_ptr<std::atomic<uint64_t>[]> replace_claim_;
    size_t replace_claim_words_ = 0;
    void PublishLevelMutation(const std::function<void(std::vector<LevelState>&)>& fn);
    void SeedValueReadSuppression(const LevelConfig& config);
    uint64_t ValueReadSuppressionMask(const LevelConfig& config) const;
    static size_t level_index_cast(uint32_t v);
    static Chunk* AttachSegmentIn(Chunk** segs, uint64_t cidx, std::mutex& guard);
    Chunk* EnsureSegment(const Layout& lay, uint64_t cidx);
    Chunk* EnsureStagingSegment(const MigrationState& mig, uint64_t cidx);
    // Staging chunk accessor for WRITE sites: attaches first. Read-only staging walks must
    // keep using StagingChunkAt behind a null check -- treating an unwritten staging chunk
    // as empty is correct, but silently skipping a WRITE is exactly the shape of the bug
    // that lost 1733 routes.
    Chunk& StagingChunkForWrite(const MigrationState& mig, uint64_t cidx);
    static void FreeChunkSegs(Chunk** segs, size_t num_segs);
    static bool CompleteMigrationChunkStorageRelease(
        const Layout& lay, MigrationState* mig, uint64_t old_chunk_idx);
    static void CollectCompletedMigrationSegments(
        MigrationState* mig, std::vector<Chunk*>* victims);
    size_t ReclaimCompletedMigrationSegments();
    Layout* layout_ = nullptr;  // read via rcu_dereference inside read-side sections
    std::atomic<bool> multi_level_enabled_{false};

    std::unique_ptr<std::atomic<uint64_t>[]> level_packed_entry_counts_;
    std::atomic<size_t> level_packed_entry_counts_len_{0};

    // Global HyperLogLog over key hashes. Live writes observe all 64 bits;
    // restart observes the high-bit prefixes retained by durable .trl
    // witnesses and treats an exhausted prefix as a censored rank. Axiom
    // currently has no key deletion operation: updates and compactions only
    // add another witness of an existing hash, while fresh inserts add one new
    // hash. Consequently an insertion-only sketch matches the lifecycle.
    // 2^14 one-byte registers cost 16 KiB/map and have ~0.81% standard error.
    static constexpr unsigned kDistinctHllPrecision = 14;
    static constexpr size_t kDistinctHllRegisters =
        size_t{1} << kDistinctHllPrecision;
    std::array<std::atomic<uint8_t>, kDistinctHllRegisters> distinct_hll_{};
    std::atomic<uint64_t> distinct_hll_observations_{0};
    void ObserveDistinctHashes(const uint64_t* hashes, size_t n);
    void ObserveDistinctHashPrefix(uint64_t hash, uint32_t known_high_bits);
    // Register-only kernel; the caller has checked known_high_bits >= precision.
    void UpdateDistinctHashRegister(uint64_t hash, uint32_t known_high_bits);
    friend struct TRLMapDistinctHashTestAccess;

    // IN-FLIGHT WRITERS PER LEVEL. level_packed_entry_counts_ is a POST-EMIT add
    // (PutHashBatchSection:4726 adds once the whole section is written), so a level going
    // empty -> populated has a window where its chunks already hold entries and the counter
    // still reads zero. ReleaseLevelSegments gates on that counter, so a sweep landing in
    // the window detaches and frees a segment a writer has already populated: ~1733 routes
    // lost per 100M, MEASURED 2026-08-02, with no invariant tripped. RCU does not help --
    // it keeps the writer from faulting, it does not keep the data.
    //
    // A writer registers here BEFORE loading the segment pointer and clears after its
    // post-emit add. Reclamation atomically changes an exact zero to CLOSED before
    // touching the pointer. It therefore either observes an existing writer and
    // declines, or prevents a new writer from entering until detachment is complete.
    //
    // Fixed kTrlMaxLevels array: per-level, never per-item, so it does not scale with
    // database size.
    // The high bit is an atomic close gate used by segment reclamation. A
    // releaser may detach storage only after changing an exact zero to CLOSED;
    // writers refuse to enter while CLOSED. This closes the check-to-detach
    // race that a plain "load == 0" cannot close.
    static constexpr uint32_t kLevelWritersClosed = uint32_t{1} << 31;
    std::atomic<uint32_t> level_writers_[kTrlMaxLevels] = {};

    // RAII registration for the above.
    struct LevelWriterGuard {
        std::atomic<uint32_t>* slot;
        explicit LevelWriterGuard(std::atomic<uint32_t>* s) : slot(s) {
            if (slot == nullptr) return;
            uint32_t state = slot->load(std::memory_order_acquire);
            for (;;) {
                if ((state & kLevelWritersClosed) != 0) {
                    std::this_thread::yield();
                    state = slot->load(std::memory_order_acquire);
                    continue;
                }
                if ((state & ~kLevelWritersClosed) ==
                    kLevelWritersClosed - 1)
                    std::abort();
                if (slot->compare_exchange_weak(
                        state, state + 1, std::memory_order_acq_rel,
                        std::memory_order_acquire))
                    break;
            }
        }
        ~LevelWriterGuard() {
            if (slot) {
                const uint32_t old =
                    slot->fetch_sub(1, std::memory_order_acq_rel);
                if (old == 0 || (old & kLevelWritersClosed) != 0) std::abort();
            }
        }
        LevelWriterGuard(const LevelWriterGuard&) = delete;
        LevelWriterGuard& operator=(const LevelWriterGuard&) = delete;
    };

    // Caller holds the shared width freeze. Admission may wait for a layout
    // publication, so it must finish before retaining that layout under RCU.
    LevelWriterGuard RegisterLevelWriterWidthFrozen(uint16_t value);

    void LevelLoadWorkerMain();
    // Returns true if the level actually widened. blocking=true waits for width_freeze_
    // instead of skipping when a sweep holds it -- only EnsureLevelCapacity does that,
    // where the widen is a precondition rather than an optimisation.
    bool WidenLevelBitspace(size_t level_index, bool blocking = false,
                            bool lazy_regeneration_widen = false,
                            uint32_t regeneration_keff_target = 0,
                            bool full_hash_regeneration = false,
                            uint32_t quotient_bsp_target = 0,
                            bool hold_background_drain = false,
                            std::optional<uint16_t> fresh_output_value = std::nullopt);

    // Narrow trigger: fill (avg entries/slot) below this fraction of a full slot
    // triggers a halving of bitspace. Held strictly below the widen fill ratio
    // (hysteresis band) so a level cannot oscillate. <= 0 disables narrowing.
    double level_load_narrow_threshold_ = 0.0;
    // K-governor enable and target negative-query FPR p: when > 0, one K is
    // maintained from distinct key-hash cardinality (via rela), and the
    // per-level bsp/la split is solved for exact resident bytes. Physical
    // version-routes instead determine mean candidate count and memory.
    // Debounce state (below) suppresses reacting to transient N swings: a
    // target must persist kGovernorStable polls before the worker steps.
    // 0 = governor off.
    double level_load_governor_fpr_ = 0.0;
    // Durable population-derived K high-water recorded at geometric layout
    // publication.  It may preserve an already-required K across restart but
    // must never be advanced solely by a physical depth change.
    std::atomic<uint32_t> regeneration_keff_floor_{0};

    // Levels in merge transition (bit i = level i; kTrlMaxLevels = 64).
    // The rewrite overlap (insert-before-remove) double-counts keys: a
    // pending OUTPUT's entries are transient copies of still-live inputs,
    // so the contract computation zeroes output levels
    // (contract_zero_mask_), and geometry actions (widen/narrow/rela) are
    // deferred map-wide while ANY transition bit is set. The actuator freeze
    // is map-wide too: migrating an unrelated level can otherwise block every
    // route sweep in the transition. The mask also prevents the governor from
    // re-lifting floor-born levels from doubled mid-window counts. Set by the
    // DB scheduler at claim/output allocation, cleared in its unclaim path.
    std::atomic<uint64_t> contract_zero_mask_{0};
    std::atomic<uint64_t> action_freeze_mask_{0};
    std::atomic<uint64_t> next_migration_ownership_epoch_{1};
    std::vector<int> governor_prev_target_;   // per-level last (bsp,la) target key
    std::vector<int> governor_stable_;        // per-level consecutive-poll count
    std::vector<long long> governor_last_migrate_;  // per-level poll of last migration
    long long governor_poll_ = 0;             // global governor poll counter
    // True iff the last full governor pass found every level at its (bsp,la)
    // target (no actionable migration needed, fired or deferred). Starts true so
    // non-governor runs and the pre-first-pass window read as settled.
    std::atomic<bool> governor_settled_{true};
    std::atomic<uint64_t> governor_rela_deferrals_{0};
    std::atomic<uint64_t> governor_transition_deferrals_{0};
    // Returns true when compaction/flush is caught up (safe to migrate without
    // starving it). Set by the DB; null = always allowed (back-compat).
    std::function<bool()> level_load_compaction_ok_;
    std::function<void()> level_load_terminal_failure_;

    std::thread level_load_thread_;
    std::atomic<bool> level_load_stop_{false};
    std::atomic<CompactionRoutePipeline*> migration_route_pipeline_{nullptr};
    double level_load_widen_threshold_ = 0.0;
    std::chrono::milliseconds level_load_poll_period_{1000};

    // All active lazy migrations share ONE existing transient allowance:
    // max(8 MiB, largest captured active-level one-bit-per-route allowance).
    // The cap is recomputed only at rare publication/retirement boundaries,
    // never summing per-level floors or scanning populations on parent copies.
    // Uncontended exact-parent admission/release is atomic. Only a saturated
    // demand operation waits, after releasing every parent chunk lock.
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "migration admission requires lock-free byte counters");
    std::atomic<uint64_t> migration_credit_live_{0};
    std::atomic<uint64_t> migration_credit_limit_{0};
    size_t migration_credit_active_ = 0; // widen_mutex_; no per-parent walk
    std::atomic<uint64_t> migration_credit_generation_{0};
    std::atomic<uint32_t> migration_credit_waiters_{0};
    std::mutex migration_credit_wait_mutex_;
    std::condition_variable migration_credit_cv_;
    std::atomic<uint32_t> migration_drain_next_level_{0};
    void RegisterMigrationTransient(MigrationState& migration);
    void UnregisterMigrationTransient(MigrationState& migration) noexcept;
    bool TryReserveMigrationTransient(MigrationState& migration, uint64_t bytes);
    void WaitForMigrationTransient(uint64_t generation);
    void ReleaseMigrationTransient(MigrationState& migration, uint64_t bytes) noexcept;
    struct MigrationTransientReservation {
        TRLMap* map = nullptr;
        MigrationState* migration = nullptr;
        uint64_t bytes = 0;
        MigrationTransientReservation(TRLMap& owner, MigrationState& state,
                                      uint64_t charge)
            : map(&owner), migration(&state), bytes(charge) {}
        ~MigrationTransientReservation() {
            if (map != nullptr) map->ReleaseMigrationTransient(*migration, bytes);
        }
        MigrationTransientReservation(const MigrationTransientReservation&) = delete;
        MigrationTransientReservation& operator=(const MigrationTransientReservation&) = delete;
    };
    std::atomic<uint64_t> lazy_widen_drain_limit_bytes_{0};
    std::atomic<uint64_t> lazy_widen_drain_peak_bytes_{0};
    std::atomic<uint64_t> lazy_widen_drain_max_parent_bytes_{0};
    std::atomic<uint64_t> lazy_widen_drain_deferrals_{0};
    // Serialized with widen_mutex_. Set to target cfg during intra-level widen; empty when steady.
    std::mutex widen_mutex_;
    // Guards on-demand segment attach for BOTH the live and staging chunk tables.
    //
    // WHY NOT widen_mutex_. Attach runs with the target CHUNK LOCK already held (see the
    // PutHashBatchSection and InsertFromHash attach sites), while the migration loop holds
    // widen_mutex_ and then takes chunk locks. Attaching under widen_mutex_ is therefore an
    // ABBA deadlock: chunk->widen against widen->chunk. It never fired while attach was rare
    // (MEASURED 0.75/s, only for released spare levels), but lazy AllocChunkSegs makes every
    // first write to a chunk an attach, which would make it routine.
    //
    // LOCK ORDER: widen_mutex_ -> chunk lock -> seg_attach_mutex_. Nothing acquires in the
    // other direction; ReleaseLevelSegments takes widen_mutex_ then this one (no chunk lock),
    // which is consistent with that total order and preserves the attach-vs-release exclusion
    // that widen_mutex_ used to provide.
    std::mutex seg_attach_mutex_;
    // ─── Regeneration-debt diagnostics ──────────────────────────────────────
    // Live entry count per VALUE (bucket id), kept OUTSIDE the RCU layout so no
    // migration/repack/re-grade has to carry it (repacks never change how many
    // entries a value holds). Maintenance is three hooks only:
    //   += n   at PutHashBatch      (the sole public insert; flush + merge both
    //                                funnel through it)
    //   = 0    at RemoveRoutesByHashBatch (the route-flip sweep retires its
    //                                input values WHOLESALE)
    //   = 0    at NotifyBucketCreated (contract: no live entries carry `value`)
    // Known small drift vs the packed count: DeltaInsert dedups (hash,value)
    // pairs and delta entries are counted before they fold; DrainDiagString
    // prints nv= beside n= so the drift is visible, not hidden. These weights
    // turn value_widths into a RATE: fcNow = sum nv/2^(bsp+w), the expected
    // false candidates from the widths entries ACTUALLY carry, where the old
    // field-width fc describes only the post-regeneration bound.
    static constexpr size_t kTrlMaxValueId = 4096;
    mutable std::array<std::atomic<uint64_t>, kTrlMaxValueId> value_entries_{};
    // Sole per-value lookup authority for this fixed range, applied AFTER all
    // packed/delta scans. Keeping a second layout-local gate would let an old
    // RCU snapshot hide an enabled output after its source routes disappear.
    // Structural layout/storage retirement still uses its existing RCU graces.
    mutable std::array<std::atomic<uint64_t>, kTrlMaxValueId / 64>
        read_suppressed_value_words_{};
    std::atomic<int64_t> transient_duplicate_entries_{0};
    std::array<std::atomic<uint32_t>, kTrlMaxLevels> retiring_level_refs_{};
    // Unlike retiring_level_refs_ (telemetry), this is a physical-geometry pin.
    // A route epoch raises it while its token owns the source writer gate;
    // geometry mutators defer that exact level until Finish.
    std::array<std::atomic<uint32_t>, kTrlMaxLevels>
        published_source_retirement_refs_{};
    // NotifyBucketCreated (width replenish == regeneration) events per level:
    // the debt-PAYDOWN rate. Deep accumulator levels are expected to sit near
    // zero under demand-driven merging — that expectation is the finding.
    mutable std::array<std::atomic<uint64_t>, kTrlMaxLevels> replenish_count_{};
    // Sampled duplication observer state (see ArmDupWatch). Per LEVEL, not per
    // entry, so it is bounded by the layout and never scales with item count.
    // `tick` carries the sampling phase ACROSS calls: resetting it per batch
    // would sample index 0 of every batch, which correlates with whatever the
    // producer happens to emit first.
    struct DupWatch {
        std::atomic<uint32_t> dst{kAllLevels};
        std::atomic<uint64_t> samples{0};
        std::atomic<uint64_t> hits{0};
        std::atomic<uint64_t> decoy_hits{0};
        std::atomic<uint64_t> tick{0};
    };
    mutable std::array<DupWatch, kTrlMaxLevels> dup_watch_{};
    void ObserveDuplication(const uint64_t* hashes, size_t n, uint16_t value);
    void ObservePublishedInsertionDuplication(
        const uint64_t* hashes, const uint8_t* retained_actions, size_t n,
        size_t insert_count, uint16_t value);
    // See AcquireSweepWidthFreeze(): shared = sweep in flight, exclusive =
    // layout/width transition (widen/narrow/rela/add-level). Always acquired
    // BEFORE widen_mutex_ by the exclusive side.
    std::shared_mutex width_freeze_;
    // Mixed-width frontier ownership is chunk-local. Fixed striping prevents
    // unrelated key-range partitions from advancing the same anonymous slot
    // concurrently without serializing the entire bottom refresh.
    static constexpr size_t kWidthRefreshLockStripes = 256;
    std::array<std::mutex, kWidthRefreshLockStripes> value_width_refresh_locks_;

    uint32_t LevelForGlobalSlotInLayout(uint64_t global_slot,
                                        const std::vector<LevelState>& lv) const;
    uint32_t LevelForChunkIdxInLayout(uint64_t chunk_idx,
                                      const std::vector<LevelState>& lv) const;
    std::vector<uint8_t> l0_log_buffer_;
    std::mutex l0_log_file_mutex_;

    // Per-SSTable hash accumulation for co-located persistence.
    // Maps sstable_id -> packed hashes (8 bytes LE each).
    // Per-sstable hash segments, sharded by segment id: concurrent writers
    // (flushers + every merge partition) each append to their OWN current
    // segment, so sharding gives them (mostly) private locks instead of one
    // global mutex acquired per key.
    static constexpr size_t kSegmentShards = 16;
    struct SegmentShard {
        std::mutex mu;
        std::unordered_map<std::string, MmapLargeVector<uint8_t>> map;
    };
    SegmentShard segment_shards_[kSegmentShards];
    SegmentShard& SegmentShardFor(const std::string& sstable_id) {
        return segment_shards_[std::hash<std::string>{}(sstable_id) % kSegmentShards];
    }

    // Hash bits written per record into the .trl segments. The stored hash is a
    // TOP-bits prefix, and every consumer of these hashes reads only the top
    // K = bitSpacePower + lookaheadBits bits of it: the slot is
    // hash >> (64 - bsp), the lookahead is the field immediately below that, and
    // the level comes from the VALUE (LevelForValue), never from the hash. So any
    // stored width >= K makes routing and removal decisions bit-identical to
    // storing the full 64 bits, while costing (64 - width)/8 fewer bytes per
    // record on the write path.
    //
    // Sized roundup8(K + 8), floor 24: at least one whole spare byte beyond K.
    // A segment is stamped once at write time and must stay >= K until its run is
    // compacted away, while K itself grows with the database (K ~ log N, to hold
    // FPR at a fixed bits-per-key). Burning the 8-15 bit buffer would take a
    // ~256x expansion of the level inside a single tier-fill, which no run
    // survives -- and every flush/merge restamps its segments at the then-current
    // K with a fresh buffer. Records stay self-describing (leading width byte),
    // so segments written before a K change remain readable after it.
    //
    // Monotone non-decreasing (max over every layout ever built, including
    // staging builds that later abort), so a narrow or a failed rebuild can only
    // leave this too WIDE -- which wastes bytes -- never too narrow, which would
    // widen the removal alias net. 0 = not yet initialized; treat as 64.
    mutable std::atomic<uint8_t> trl_segment_hash_bits_{0};
    // Times a loaded segment was found narrower than the CURRENT K. Should stay
    // 0; see CheckSegmentHashWidth.
    mutable std::atomic<uint64_t> trl_narrow_segment_events_{0};

    std::string trlmap_dir_;
    // Recovery sizes the empty map before inserting replayed routes.  This
    // avoids materialising every durable witness at the constructor's seed K
    // and then migrating it after Open, which both violates unified-K and
    // turns an otherwise transient seed geometry into the reported segpeak.
    double replay_target_fpr_ = 0.0;
    // Startup-only loan; Replay releases its workspace before memtables start.
    size_t replay_pipeline_bytes_ = 0;
    bool replay_ok_ = false;
    uint64_t layout_epoch_ = 0;
    uint32_t durable_tail_level_keff_ = 0;
    int current_l0_log_fd_ = -1;
    std::string current_l0_log_path_;
    int current_chk_fd_ = -1;
    std::string current_chk_path_;
    uint64_t checkpoint_next_chunk_ = 0;
    std::vector<std::string> active_files_;
    std::mutex active_files_mutex_;
    uint32_t l0_entries_since_flush_ = 0;

    std::atomic<uint64_t> insertions_since_checkpoint_{0};
    bool enable_checkpoint_worker_ = false;
    std::thread checkpoint_worker_;
    std::atomic<bool> checkpoint_worker_stop_{false};

    // Persistence sequence: 0 reserved for bootstrap .chk; starts at 1.
    std::atomic<uint64_t> persistence_sequence_;

    // Writer-slot counting semaphore.
    size_t persistence_writer_count_;
    size_t persistence_sem_count_;
    std::mutex persistence_sem_mutex_;
    std::condition_variable persistence_sem_cv_;

    uint64_t HashKey(const uint8_t* key, size_t keyLen) const;
    static uint64_t LCM(uint64_t a, uint64_t b);
    static std::vector<uint64_t> GenerateContinuationBitMask(uint32_t bitsPerEntry);
    void AppendL0LogEntry(const Layout& lay, uint64_t hash, uint16_t value);
    void AppendToSstableSegment(const Layout& lay, uint64_t hash, const std::string& sstable_id);
    bool LoadLayoutFromLogIfPresent(std::vector<LevelConfig>* out_levels);
    // The prepared layout may not yet be visible to readers. Persistence
    // failure is sticky until reconstruction, including on an unbound map.
    void AppendLayoutLogRecord(const Layout* prepared = nullptr);
    std::vector<uint8_t> EncodeLayoutLogRecord(uint64_t epoch, const Layout& layout) const;
    int layout_log_error_ = 0;
    void RebuildFromLevelConfigs(const std::vector<LevelConfig>& cfgs,
                                 bool enforce_uniform_k = true);
    bool ReplayLegacyCheckpointLog(const std::vector<std::string>& chk_paths,
                                   const std::vector<std::string>& log_paths);
    // Allocates the chunk table + lock bitmap for the given level set and wraps
    // them in a heap Layout without active migrations. Throws on failure.
    static Layout* BuildLayoutOrThrow(std::vector<LevelState> levels, uint64_t bit_space_size);
    static std::shared_ptr<LevelStorage> BuildLevelStorageOrThrow(size_t num_chunks);
    // Centralized physical access seam. Callers route with a global logical
    // chunk id; these helpers resolve it into the owning level's local
    // storage/lock namespace.
    static void LockLayoutChunk(const Layout& lay, uint64_t chunk_idx);
    static bool TryLockLayoutChunk(const Layout& lay, uint64_t chunk_idx);
    // Diagnostic variant used only by the published compaction kernels. The
    // lock primitive timestamps the slow path after its initial CAS fails, so
    // uncontended mutation retains the ordinary fast path and `wait_ns`
    // measures actual chunk ownership contention rather than clock overhead.
    static void LockLayoutChunkProfiled(
        const Layout& lay, uint64_t chunk_idx,
        PublishedChunkLockStats* stats);
    static void UnlockLayoutChunk(const Layout& lay, uint64_t chunk_idx);
    static bool LayoutChunkSegmentAttached(const Layout& lay, uint64_t chunk_idx);
    static void LockLevelChunk(const LevelState& level, uint64_t chunk_idx);
    static void LockLevelChunkProfiled(const LevelState& level,
                                       uint64_t chunk_idx,
                                       PublishedChunkLockStats* stats);
    static void UnlockLevelChunk(const LevelState& level, uint64_t chunk_idx);
    static bool LevelChunkSegmentAttached(const LevelState& level,
                                          uint64_t chunk_idx);
    static Chunk* LoadLevelChunk(const LevelState& level, uint64_t chunk_idx);
    static Chunk& LevelChunkAt(const LevelState& level, uint64_t chunk_idx);
    Chunk* EnsureLevelSegment(const LevelState& level, uint64_t chunk_idx);
    static void LockStagingChunk(const MigrationState& mig, uint64_t chunk_idx);
    static void UnlockStagingChunk(const MigrationState& mig, uint64_t chunk_idx);
    // Frees a snapshot's OWN storage: chunk table (destructing chunks) and lock
    // bitmap. Does not touch MigrationState. Safe only after no reader can hold
    // the snapshot (post-grace-period, destructor, or never-published).
    static void FreeLayoutTables(Layout* lay) noexcept;
    static void FreeLayoutEntriesInAllocationOrder(
        Layout* lay, const DiagnosticContext& diagnostics) noexcept;
    // Drops staging level-store references and frees the changed level's
    // authority array. Shared stores survive in any published successor.
    static void FreeMigrationState(MigrationState* mig) noexcept;
    void InsertFromHash(uint64_t hash, uint16_t value, bool appendToLog = true,
                       const std::string& sstable_id = std::string(),
                       bool acquire_lock = true);
    void RemoveOneEntryAt(const Layout& lay, uint64_t chunkIdx, uint32_t entryIndex,
                          uint64_t slot, bool removingLastInSlot);
    // Side worker for RemoveMatchingFromLevel: operates on one side's tables
    // (live or staging) with that side's LevelState (so matching predicates are
    // side-correct). Returns false iff recheck_mig showed the chunk flipped to
    // staging after locking — the caller then retries on the staging side.
    bool RemoveMatchingFromLevelSide(const LevelState& st, Chunk** chunk_segs,
                                     std::atomic<uint8_t>* lock_table,
                                     uint32_t level_idx, uint64_t hash,
                                     std::unordered_map<uint16_t, int>& to_remove,
                                     const MigrationState* recheck_mig);
    // Shared core of WidenLevelBitspace, NarrowLevelBitspace and AddLevel
    // (widen_mutex_ must be held): rebuild the layout for new_cfgs via the
    // staging migration. Exactly one of widened_level / narrowed_level may be
    // >= 0. widened_level >= 0: that level's bitSpacePower grew by one or more
    // bits (its chunks split-repack and its value_widths lose the same prefix).
    // narrowed_level >= 0: that level's bitSpacePower shrank by one (its sibling
    // chunk pairs merge-repack, chunks after it shift down, its value_widths
    // increment). Both -1: pure level append (every chunk handle-transfers, new
    // level empty).
    void RebuildLayoutForConfigs(const std::vector<LevelConfig>& new_cfgs,
                                 int widened_level, int narrowed_level = -1,
                                 int relad_level = -1, int resized_empty_level = -1,
                                 bool lazy_regeneration_widen = false,
                                 bool full_hash_regeneration = false,
                                 bool hold_background_drain = false,
                                 std::optional<uint16_t> fresh_output_value = std::nullopt);
    // Publish a geometry/encoding change for a structurally empty level
    // without opening a migration. Other levels keep level-local authority
    // across logical rebases and adopt this state at their own completion.
    // Caller holds width_freeze_ exclusively and widen_mutex_.
    bool PublishIndependentEmptyLevelMutationLocked(
        const std::vector<LevelConfig>& new_cfgs, size_t level_index,
        EmptyLevelBirth* why = nullptr);
    bool PrepareLazyWidenParentForHashWidthFrozen(const Layout& lay,
                                                  uint32_t level_idx,
                                                  uint64_t hash);
    struct PublishedSplitInsertion {
        const uint64_t* hashes;
        size_t count;
        uint16_t value;
        bool append_to_run;
        PublishedChunkLockStats* stats;
    };
    static_assert(sizeof(PublishedSplitInsertion) <= 64,
                  "split request must remain fixed-size control metadata");
    bool MigrateLazyWidenParentWidthFrozen(const Layout& lay,
                                           uint32_t level_idx,
                                           uint64_t old_chunk_idx,
                                           bool demand,
                                           const PublishedSplitInsertion* insertion = nullptr);
    bool MigrateLazyNarrowPairWidthFrozen(const Layout& lay,
                                         uint32_t level_idx,
                                         uint64_t old_chunk_idx,
                                         bool demand);
    void PrepareLazyWidenParentsForHashesWidthFrozen(const Layout& lay,
                                                     uint32_t level_idx,
                                                     const uint64_t* hashes,
                                                     size_t n);
    void CompleteLazyWidenMigrationLocked(Layout* migration_layout, uint32_t level_idx,
                                          uint64_t* tail_flips,
                                          uint64_t* tail_split_ns);
    // Drain a published quotient widen while ordinary route work remains
    // admitted through the same shared width freeze. Returns true when it
    // observed an incremental migration (completed or still in progress).
    bool DrainLazyWidenMigration();
    bool DrainLazyWidenMigrationUnlocked(uint32_t level_idx, const LevelStorage* expected_storage);
    void RemoveMatchingFromLevel(const Layout& lay, uint32_t level_idx, uint64_t hash,
                                 std::unordered_map<uint16_t, int>& to_remove);
    // One batched removal request for RemoveRoutesByHashBatch. Chunk, slot,
    // and lookahead are pure functions of hash plus the frozen LevelState, so
    // retaining them here multiplied compaction scratch without adding any
    // information. consumed_mask tracks which shared values are spent.
    struct RemoveBatchItem {
        uint64_t hash;
        uint64_t consumed_mask;  // bit i set = shared values[i] already removed
    };
    static_assert(sizeof(RemoveBatchItem) == 16);
    using RemoveBatchItems = MmapLargeVector<RemoveBatchItem>;
    // Grouped-by-chunk core: one in-place linear repack per touched chunk,
    // dropping ≤1 entry per (item, shared value). Migration-redirected chunks
    // and sparse groups fall back to per-hash RemoveMatchingFromLevel.
    // INSERT DELTA (Bentley-Saxe applied to the index). PutHashBatchSection costs
    // O(occupied slots) in every chunk a batch touches, and a 64-bit-hash batch
    // spans the level, so cost is per CALL -- proven by intervention: consolidating
    // sweep calls cut RemoveMatchingBatchFromLevel 7.29% -> 1.66%. Batching is now
    // exhausted (one call per flush, one per merge), so the remaining O(M) term
    // needs buffering: hold routes in a small EXACT map and fold into the main
    // structure once per N flushes, paying O(M) once instead of every time.
    //
    // EXACT, deliberately NOT a second quotient filter. A CQF delta would
    // duplicate the chunk table, runend encoding, lookahead registry, governor,
    // migration redirects and the removal path -- in code that has produced route
    // loss twice. An exact map contributes ZERO false positives, so this buys
    // insert throughput without spending any of the FPR-vs-memory budget, and
    // entries waiting in the delta are not yet loading the main filter.
    //
    // Sharded because a single mutex would serialise every flush thread against
    // every reader. delta_cap_ == 0 folds immediately => identical behaviour.
    static constexpr size_t kDeltaShards = 16;
    struct DeltaShard {
        std::mutex mu;
        std::unordered_map<uint64_t, std::vector<uint16_t>> map;
    };
    std::array<DeltaShard, kDeltaShards> delta_;
    std::atomic<size_t> delta_entries_{0};
    size_t delta_cap_ = 0;
    static size_t DeltaShardFor(uint64_t hash) {
        return static_cast<size_t>(hash >> 58) & (kDeltaShards - 1);
    }
    void DeltaInsert(const uint64_t* hashes, size_t n, uint16_t value);
    void DeltaFold();
    // Value-only delta purge (arch v2 4e reset path -- no hash list). Public:
    // called by compaction before ResetLevelSlot.
public:
    void PurgeDeltaValues(const std::vector<uint16_t>& values);
private:
    void DeltaRemoveValues(const uint64_t* hashes, size_t n,
                           const std::vector<uint16_t>& values);
    void RemoveMatchingBatchFromLevel(const Layout& lay, uint32_t level_idx,
                                      const std::vector<uint16_t>& values,
                                      RemoveBatchItems& items,
                                      bool exact_shrink,
                                      bool refresh_full_width = false,
                                      size_t range_begin = 0,
                                      size_t range_end = SIZE_MAX,
                                      bool presorted = false,
                                      const LevelState* forced_side = nullptr);
    // Compaction-specialized mutation over the already sorted coupled stream.
    // Remaining provenance bits are consumed in place while each touched
    // chunk is compacted once. `retained_actions` is null outside a stable
    // width epoch; otherwise 1 means a retained old-width witness still needs
    // refresh and the kernel advances it through claimed/appended states.
    uint64_t MutatePublishedRoutesBySortedProvenanceWidthFrozen(
        const uint64_t* hashes, uint8_t* masks, size_t n,
        size_t mask_bytes, const std::vector<uint16_t>& values,
        uint16_t output_value, uint8_t* retained_actions,
        bool refresh_stable, bool skip_output_level,
        PublishedChunkLockStats* lock_stats);
    // Same-level relocation and stable-bottom width epochs install newcomers,
    // retire source contributors, and (for width epochs) regenerate a retained
    // witness in one atomic chunk
    // replacement. Returns the logical source contributors consumed from the
    // destination physical level (main table plus an optional exact delta).
    uint64_t FusePublishedDestinationWidthFrozen(
        const uint64_t* hashes, uint8_t* masks, size_t n,
        size_t mask_bytes, const std::vector<uint16_t>& values,
        uint16_t output_value, uint8_t* retained_actions,
        size_t insert_count, PublishedChunkLockStats* lock_stats);
    bool RefreshRoutesBySortedHashBatchWidthFrozen(
        const uint64_t* hashes, size_t n, uint16_t value);
    void CompactWithLayout(const Layout& lay, const uint8_t* key, size_t keyLen,
                           uint16_t new_value, const std::vector<uint16_t>& old_values,
                           const std::string& sstable_id);
    // Hash-taking core of CompactWithLayout (in-run repack: same-level removes
    // + tail-append insert in one pass; redirect-aware).
    void CompactHashWithLayout(const Layout& lay, uint64_t hash, uint16_t new_value,
                               const std::vector<uint16_t>& old_values,
                               const std::string& sstable_id);

    size_t GetSerializedChunkSizeLocked(const Layout& lay, uint64_t chunkIdx) const;
    size_t SerializeChunkLocked(const Layout& lay, uint64_t chunkIdx, uint8_t* out,
                                size_t outCapacity);

    // Route a value to a level index (multi-level mode).
    // Returns 0 in single-level mode.
    uint32_t LevelForValue(const std::vector<LevelState>& levels, uint16_t value) const;
    uint32_t LevelForChunkIdx(const std::vector<LevelState>& levels, uint64_t chunkIdx) const;

    void ResetLevelPackedEntryCountsForLayout(size_t num_levels);
    void RecountLevelPackedEntryCountsFromChunks(const Layout& lay);

    // Layout migration (widen): the old chunk table stays live while chunks are
    // migrated one-by-one into staging; per-chunk routing during the window is
    // driven by LevelState::migration (see MigrationState above). Per-chunk mutual
    // exclusion is unchanged: the migration loop holds the live chunk's lock
    // for the copy-out, and all staging writes take the staging chunk's lock.
    void BuildLevelStatesFromConfigs(const std::vector<LevelConfig>& cfgs,
                                     std::vector<LevelState>* out_levels,
                                     uint64_t* out_bit_space_size,
                                     bool enforce_uniform_k = true) const;
    uint64_t GlobalSlotForHashAndValueWithLevels(uint64_t hash, uint16_t value,
                                                 const std::vector<LevelState>& levels,
                                                 uint32_t* out_level_idx,
                                                 uint64_t* out_local_slot) const;
    // Widen migration primitive: split parent chunk cidx of the widened level
    // into its two staging children (old slot s -> new slots 2s/2s+1, both in
    // the same child) by sequential stream repack — a counting pass sizes the
    // children exactly, then one linear walk writes both child streams
    // append-only. No positional scans, no shifts. Caller holds the parent's
    // chunk lock; children are exclusive to this parent until valid[] flips.
    // Optional all-selected, sorted newcomer stream belongs to this parent.
    // Unsupported fusion returns false before modifying any child. The
    // ordinary no-insertion migration always uses the existing split path.
    bool SplitRepackWidenedChunk(Layout& snap, MigrationState& mig,
                                 size_t level_index, uint64_t cidx,
                                 const PublishedSplitInsertion* insertion = nullptr);
    // Narrow migration primitive (mirror of split-repack): merge the two live
    // sibling chunks (old slots 2s / 2s+1 -> new slot s) of the narrowed level
    // into a single staging child. new_local_chunk is the child's index within
    // the new (narrowed) level; it reads old chunks 2*new_local_chunk and
    // 2*new_local_chunk+1. Each entry's slot-distinguishing bit demotes back to
    // its lookahead MSB (width += 1); the two source runs for a merged slot are
    // concatenated (old slot 2s first) and their continuation recomputed. Caller
    // holds both parent chunks' locks; the child is exclusive until valid[] flips.
    void MergeRepackNarrowedChunk(Layout& snap, MigrationState& mig,
                                  size_t level_index, uint64_t new_local_chunk);
    bool NarrowLevelBitspace(size_t level_index);
    // La-repack migration primitive: bsp/slots/bitmap/elementCount are unchanged
    // (identity chunk mapping); only the entry stream is repacked from the old
    // lookahead-field width to the new one. la decrease drops each entry's low
    // (w - la_new) valid bits (value_widths clamp to la_new); la increase widens
    // the field with zero-pad headroom (widths unchanged). Caller holds the live
    // chunk's lock; the child is exclusive until valid[] flips.
    void ReLaRepackChunk(Layout& snap, MigrationState& mig,
                         size_t level_index, uint64_t cidx);
    // Same identity migration, using bounded, independent segment workers.
    // Caller retains exclusive width/layout ownership until every worker joins.
    void RepackWidthMigrationChunks(Layout& snap, MigrationState& mig,
                                    size_t level_index);
    // Set a level's lookahead field to la_new (bsp fixed) to move K = bsp+la
    // toward a target. Clamped to [1, 56] and bsp+la_new <= 64. Governor calls
    // are nonblocking and retry on their next poll; blocking is reserved for
    // compaction-owned regeneration boundaries where K is a precondition.
    bool RelaLevelBitspace(size_t level_index, uint32_t la_new, bool blocking);
};

} // namespace axiom

#endif // TRL_MAP_H
