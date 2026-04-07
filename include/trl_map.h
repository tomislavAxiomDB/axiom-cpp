#ifndef TRL_MAP_H
#define TRL_MAP_H

#include <chrono>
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

// Compile-time chunk granularity: 2^N slots per chunk (bitmap bits) and per lock region.
// Override at build time, e.g. -DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=11 for 2048 slots/chunk.
#ifndef AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2
#define AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 10
#endif

namespace axiom {

inline constexpr unsigned kTrlSlotsPerChunkLog2 =
    static_cast<unsigned>(AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2);
inline constexpr uint64_t kTrlSlotsPerChunk = 1ULL << kTrlSlotsPerChunkLog2;
inline constexpr size_t kTrlChunkBitmapBytes = static_cast<size_t>(kTrlSlotsPerChunk / 8ULL);

static_assert(kTrlSlotsPerChunkLog2 >= 3 && kTrlSlotsPerChunkLog2 <= 24,
              "AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 must be between 3 and 24");

inline constexpr uint64_t TrlSlotChunkIndex(uint64_t global_slot) {
    return global_slot >> kTrlSlotsPerChunkLog2;
}
inline constexpr uint64_t TrlSlotBitOffsetInChunk(uint64_t global_slot) {
    return global_slot & (kTrlSlotsPerChunk - 1ULL);
}

// Chunk represents one bitmap region of kTrlSlotsPerChunk bits in the global slot space.
// Each chunk contains entry data with fixed-width entries
struct Chunk {
    static constexpr size_t kBitmapBytes = kTrlChunkBitmapBytes;
    std::array<uint8_t, kBitmapBytes> bitmap; // kTrlSlotsPerChunk-slot bitmap for this chunk
    uint8_t* entries = nullptr;
    uint32_t elementCount = 0;   // packed entries in this chunk
    uint32_t capacityBytes = 0;  // bytes malloc/realloc'd for `entries`; 0 => derive from HeapAllocationSize(elementCount) only

    Chunk() = default;
    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;
    Chunk(Chunk&&) = default;
    Chunk& operator=(Chunk&&) = default;

    ~Chunk() {
        if (entries != nullptr) {
            std::free(entries);
        }
    }
};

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
                    bool enableCheckpointWorker = false);

    // Segmented multi-level constructor.
    // NOTE: Persistence/checkpoint/replay is currently only supported for the single-level
    // constructor. Multi-level mode is in-memory only for now.
    explicit TRLMap(const std::vector<LevelConfig>& levels,
                    size_t persistenceWriterCount = 1,
                    const std::string& trlmapDir = "",
                    bool enableCheckpointWorker = false);

    ~TRLMap();

    TRLMap(const TRLMap&) = delete;
    TRLMap& operator=(const TRLMap&) = delete;
    TRLMap(TRLMap&&) = delete;
    TRLMap& operator=(TRLMap&&) = delete;

    std::vector<uint16_t> Get(const uint8_t* key, size_t keyLen);

    void Put(const uint8_t* key, size_t keyLen, uint16_t value,
             const std::string& sstable_id = std::string());

    // Compaction primitive: for this key, remove one entry per old_value, then insert one entry
    // for new_value (the compacted output run). Call once per key during merge.
    // When sstable_id is non-empty, appends the key's hash to that segment (same as Put), so
    // TakeSstableSegment can persist it; the append is atomic with the insert.
    void Compact(const uint8_t* key, size_t keyLen, uint16_t new_value,
                 const std::vector<uint16_t>& old_values,
                 const std::string& sstable_id = std::string());

    // Append a deeper level segment.
    // Multi-level mode only.
    bool AddLevel(const LevelConfig& level);

    // Retrieve the packed hash vector for the given sstable_id and remove its entry.
    // Returns the vector of hashes (8 bytes each, little-endian). Empty if not found.
    std::vector<uint8_t> TakeSstableSegment(const std::string& sstable_id);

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

    // Recover TRLMap state from disk. Scans trlmap_dir_ for .trl files (co-located
    // with SSTables), parses bucket from filename, and inserts hashes. Returns true on success.
    // Starts the checkpoint worker at the end if enable_checkpoint_worker_ is set.
    bool Replay();

    // Start/stop the background checkpoint worker thread.
    void StartCheckpointWorker();
    void StopCheckpointWorker();

    // Relaxed counter per level: total packed entries in that level's chunks. Updated on Put
    // insert, RemoveOneEntryAt, and Compact. Resized to zero when layout is rebuilt.
    uint64_t GetLevelPackedEntryCount(size_t level_index) const;

    // Single background thread: each poll period, scans levels in order (one level at a time).
    // Widen when load exceeds widen_load_threshold (see below). At most one migration at a time.
    //
    // Threshold semantics (same parameter, two ranges):
    //   - If widen_load_threshold <= 1.0 (legacy): widen when
    //       (packed_entries / chunkCount) > widen_load_threshold * kTrlSlotsPerChunk
    //     i.e. average packed entries per bitmap slot > threshold (e.g. 0.6).
    //   - If widen_load_threshold > 1.0: widen when average logical packed bits per bitmap slot
    //       (packed_entries * bitsPerEntry) / (chunkCount * kTrlSlotsPerChunk) > threshold
    //     typical values ~6–8 (scales with bitsPerEntry as layout narrows).
    // Idempotent: stops any existing worker before starting. StopLevelLoadWorkers in destructor.
    void StartLevelLoadWorkers(double widen_load_threshold, std::chrono::milliseconds poll_period);
    void StopLevelLoadWorkers();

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
    //   + numEntries_i * (lookaheadBits_i + valueBits_i + 2). Lock arrays excluded.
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
    std::atomic<uint8_t>* lockBitmap_;
    Chunk* chunks_;
    size_t numChunks_;
    uint64_t bitSpaceSize_;
    uint64_t lookaheadConsumed_;

    // Multi-level directory (level segmentation).
    // levels_[i] owns slots [baseSlot, baseSlot + (1<<bitSpacePower)).
    struct LevelState {
        LevelConfig cfg;
        uint64_t baseSlot = 0;
        uint64_t slotCount = 0;      // == 1<<cfg.bitSpacePower
        uint64_t baseChunk = 0;      // baseSlot / kTrlSlotsPerChunk
        uint64_t chunkCount = 0;     // slotCount / kTrlSlotsPerChunk
        uint32_t bitsPerEntry = 0;   // == 2 + cfg.lookaheadBits + cfg.valueBits
        std::vector<uint64_t> continuationBitMask;
    };
    std::vector<LevelState> levels_;
    bool multi_level_enabled_ = false;

    std::unique_ptr<std::atomic<uint64_t>[]> level_packed_entry_counts_;
    size_t level_packed_entry_counts_len_ = 0;

    void LevelLoadWorkerMain();
    void WidenLevelBitspace(size_t level_index);

    std::thread level_load_thread_;
    std::atomic<bool> level_load_stop_{false};
    double level_load_widen_threshold_ = 0.0;
    std::chrono::milliseconds level_load_poll_period_{1000};

    // Serialized with widen_mutex_. Set to target cfg during intra-level widen; empty when steady.
    std::vector<std::optional<LevelConfig>> level_pending_cfg_;
    std::mutex widen_mutex_;

    // Protects staging pointer lifetime: shared_lock while using staging tables; unique_lock in finalize
    // before freeing staging. Prevents LockStagingChunk after another thread has freed staging_lock_bitmap_.
    mutable std::shared_mutex staging_visibility_mutex_;

    uint32_t LevelForGlobalSlotInLayout(uint64_t global_slot,
                                        const std::vector<LevelState>& lv) const;
    uint32_t LevelForChunkIdxInLayout(uint64_t chunk_idx,
                                      const std::vector<LevelState>& lv) const;
    void InsertPackedEntry(uint64_t global_slot, uint32_t level_idx, uint64_t lookahead,
                           uint64_t value_local, uint64_t consumed_bit, bool acquire_lock,
                           bool increment_level_counter);

    std::vector<uint8_t> l0_log_buffer_;
    std::mutex l0_log_file_mutex_;

    // Per-SSTable hash accumulation for co-located persistence.
    // Maps sstable_id -> packed hashes (8 bytes LE each).
    std::unordered_map<std::string, std::vector<uint8_t>> sstable_hash_segments_;
    std::mutex sstable_segments_mutex_;

    std::string trlmap_dir_;
    uint64_t layout_epoch_ = 0;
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
    void LockChunk(uint64_t chunkIdx);
    void UnlockChunk(uint64_t chunkIdx);
    void AppendL0LogEntry(uint64_t hash, uint16_t value);
    void AppendToSstableSegment(uint64_t hash, const std::string& sstable_id);
    bool LoadLayoutFromLogIfPresent(std::vector<LevelConfig>* out_levels);
    bool AppendLayoutLogRecord();
    void RebuildFromLevelConfigs(const std::vector<LevelConfig>& cfgs);
    void AllocateStorageOrThrow();
    void InsertFromHash(uint64_t hash, uint16_t value, bool appendToLog = true,
                       const std::string& sstable_id = std::string(),
                       bool acquire_lock = true);
    void RemoveOneEntryAt(uint64_t chunkIdx, uint32_t entryIndex, uint64_t slot,
                          bool removingLastInSlot);

    size_t GetSerializedChunkSizeLocked(uint64_t chunkIdx) const;
    size_t SerializeChunkLocked(uint64_t chunkIdx, uint8_t* out, size_t outCapacity);

    // Route a value to a level index (multi-level mode).
    // Returns 0 in single-level mode.
    uint32_t LevelForValue(uint16_t value) const;
    uint32_t LevelForChunkIdx(uint64_t chunkIdx) const;

    // Compute global slot index for (hash,value) in multi-level mode.
    // Returns slot and writes level index and local slot.
    uint64_t GlobalSlotForHashAndValue(uint64_t hash, uint16_t value, uint32_t* outLevelIdx, uint64_t* outLocalSlot) const;

    void ResetLevelPackedEntryCountsForLayout();
    void RecountLevelPackedEntryCountsFromChunks();

    // Layout migration (widen): old chunk table stays live while chunks are migrated one-by-one
    // into staging. migration_old_chunk_valid_[c]==1 => Get/Put use old chunks_[c]; 0 => use
    // levels_staging_ + chunks_staging_ with GlobalSlotForHashAndValueWithLevels.
    //
    // Locking (mutual exclusion per chunk):
    // - Live chunk c: WidenLevelBitspace holds LockChunk(c) for the whole copy out of c; InsertFromHash/Get
    //   take LockChunk(c) before touching chunks_[c]. So migration of c cannot run concurrently with a
    //   Get/Put whose live route uses c, and vice versa.
    // - Staging chunk s: all writers (migration copies and InsertFromHash/Get staging paths) take
    //   LockStagingChunk(s) via InsertPackedEntryInto(..., acquire_lock=true) or direct LockStagingChunk.
    //   Finalize locks every staging chunk before swapping pointers, so no access runs against freed staging.
    std::atomic<bool> layout_migration_in_progress_{false};
    size_t migration_old_num_chunks_ = 0;
    std::atomic<uint8_t>* migration_old_chunk_valid_ = nullptr;

    Chunk* chunks_staging_ = nullptr;
    std::atomic<uint8_t>* staging_lock_bitmap_ = nullptr;
    size_t num_chunks_staging_ = 0;
    std::vector<LevelState> levels_staging_;

    void BuildLevelStatesFromConfigs(const std::vector<LevelConfig>& cfgs,
                                     std::vector<LevelState>* out_levels,
                                     uint64_t* out_bit_space_size) const;
    void AllocateStagingStorageOrThrow(size_t num_chunks);
    void FreeStagingStorage();
    void LockStagingChunk(uint64_t chunk_idx);
    void UnlockStagingChunk(uint64_t chunk_idx);
    uint64_t GlobalSlotForHashAndValueWithLevels(uint64_t hash, uint16_t value,
                                                 const std::vector<LevelState>& levels,
                                                 uint32_t* out_level_idx,
                                                 uint64_t* out_local_slot) const;
    void InsertPackedEntryInto(Chunk* chunk_table, std::atomic<uint8_t>* lock_table,
                               const std::vector<LevelState>& levels, uint64_t global_slot,
                               uint32_t level_idx, uint64_t lookahead, uint64_t value_local,
                               uint64_t consumed_bit, bool acquire_lock, bool increment_level_counter);
    void AbortLayoutMigrationNoexcept() noexcept;
};

} // namespace axiom

#endif // TRL_MAP_H
