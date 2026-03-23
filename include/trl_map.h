#ifndef TRL_MAP_H
#define TRL_MAP_H

#include <cstdint>
#include <cstdlib>
#include <string>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <condition_variable>
#include <thread>
#include <vector>

namespace axiom {

// Chunk represents a 1024-bit region of the global bitmap
// Each chunk contains entry data with fixed-width entries
struct Chunk {
    uint8_t* entries;        // Raw pointer to entries array
    uint32_t elementCount;    // Number of entries

    Chunk() : entries(nullptr), elementCount(0) {}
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
    // Continuation-bit stats for one chunk.
    // In the current encoding, each non-empty slot contributes exactly one entry with
    // continuation_bit = 1 (the slot boundary), and the remaining entries in that slot
    // have continuation_bit = 0.
    struct ChunkContinuationStats {
        uint64_t chunkIdx = 0;
        uint32_t entryCount = 0;          // chunks_[chunkIdx].elementCount
        uint32_t nonEmptySlots = 0;       // popcount of bitmap bits for this chunk (1024 slots)
        uint32_t continuationOnes = 0;    // scanned from chunk entry bitstream
        uint32_t continuationZeros = 0;   // = entryCount - continuationOnes
        bool continuationOnesMatchesNonEmptySlots = false;

        double p1 = 0.0;                  // continuationOnes / entryCount
        double avgEntriesPerNonEmptySlot = 0.0; // entryCount / nonEmptySlots
        double binaryEntropyBitsPerEntry = 0.0; // h2(p1), upper bound for optimal coding
    };

    explicit TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits = 8, uint8_t valueBits = 8,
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

    // Retrieve the packed hash vector for the given sstable_id and remove its entry.
    // Returns the vector of hashes (8 bytes each, little-endian). Empty if not found.
    std::vector<uint8_t> TakeSstableSegment(const std::string& sstable_id);

    void DumpChunk(uint64_t chunkIdx);

    // Inspect continuation-bit distribution for one chunk.
    // This is intended for diagnostics/tests and is not optimized for production use.
    ChunkContinuationStats GetChunkContinuationStats(uint64_t chunkIdx);

    // Inspect continuation-bit distribution for all chunks.
    std::vector<ChunkContinuationStats> GetAllChunksContinuationStats();

    // For testing/diagnostics: return entry indices i where continuation_bit equals
    // contIsOne (true => continuation=1, false => continuation=0) for a given chunk.
    // The returned indices are in increasing order.
    std::vector<uint32_t> GetChunkContinuationPositions(uint64_t chunkIdx, bool contIsOne);

    // Chunk serialization. Format: [header:13][bitmap:128][payload].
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

private:
    uint8_t* bitmap_;
    size_t bitmapSize_;
    std::atomic<uint8_t>* lockBitmap_;
    Chunk* chunks_;
    size_t numChunks_;
    uint64_t bitSpaceSize_;
    uint64_t bitSpacePower_;
    uint64_t lookaheadConsumed_;
    uint8_t lookaheadBits_;
    uint8_t valueBits_;
    uint32_t bitsPerEntry_;
    std::vector<uint64_t> continuationBitMask_;

    std::vector<uint8_t> l0_log_buffer_;
    std::mutex l0_log_file_mutex_;

    // Per-SSTable hash accumulation for co-located persistence.
    // Maps sstable_id -> packed hashes (8 bytes LE each).
    std::unordered_map<std::string, std::vector<uint8_t>> sstable_hash_segments_;
    std::mutex sstable_segments_mutex_;

    std::string trlmap_dir_;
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
    void GenerateContinuationBitMask();
    void LockChunk(uint64_t chunkIdx);
    void UnlockChunk(uint64_t chunkIdx);
    void AppendL0LogEntry(uint64_t hash, uint16_t value);
    void AppendToSstableSegment(uint64_t hash, const std::string& sstable_id);
    void InsertFromHash(uint64_t hash, uint16_t value, bool appendToLog = true,
                       const std::string& sstable_id = std::string(),
                       bool acquire_lock = true);
    void RemoveOneEntryAt(uint64_t chunkIdx, uint32_t entryIndex, uint64_t slot,
                          bool removingLastInSlot);

    size_t GetSerializedChunkSizeLocked(uint64_t chunkIdx) const;
    size_t SerializeChunkLocked(uint64_t chunkIdx, uint8_t* out, size_t outCapacity);
};

} // namespace axiom

#endif // TRL_MAP_H
