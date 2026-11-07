#ifndef WAL_H
#define WAL_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <memory>
#include <system_error>
#include "mmap_large_allocator.h"
#include "diagnostic.h"

namespace axiom {

class WalWritePipeline;

// Configuration for WAL behavior
struct WALConfig {
    // Maximum bytes before flushing WAL buffer (default: 64KB)
    // RocksDB uses up to 1MB, but 64KB is a good starting point
    size_t max_bytes_threshold = 64 * 1024;
    
    // Maximum number of entries before flushing WAL buffer (default: 1000)
    size_t max_entries_threshold = 1000;
    
    // Path to WAL file
    std::string wal_file_path;
    
    // Number of memtables (for round-robin selection)
    size_t num_memtables = 4;
    bool framed = false; // v3 checksummed, replayable stream; legacy codec tests keep v2.
};

// WAL buffer structure for batching writes.
// Entries serialize straight into one flat reserved byte buffer (wire format)
// as they arrive — the previous vector-of-vectors staging cost two heap
// allocations per entry, and flushing it issued FOUR write() syscalls per
// entry; together with the per-batch fsync that was ~4.7us of every Put
// (measured: removing the WAL took a single writer from 186k to 449k puts/s).
// Flat staging + one write() per flush removes all of it.
class WALByteBuffer {
public:
    WALByteBuffer()
        : storage_(MmapLargeAllocator<UninitializedByte>(
              "axiom-wal-buffer")) {}
    void reserve(size_t bytes) { storage_.reserve(bytes); }
    void resize(size_t bytes) { storage_.resize(bytes); }
    void clear() noexcept { storage_.clear(); }
    [[nodiscard]] bool empty() const noexcept { return storage_.empty(); }
    [[nodiscard]] size_t size() const noexcept { return storage_.size(); }
    [[nodiscard]] size_t max_size() const noexcept { return storage_.max_size(); }
    [[nodiscard]] uint8_t* data() noexcept {
        return reinterpret_cast<uint8_t*>(storage_.data());
    }
    [[nodiscard]] const uint8_t* data() const noexcept {
        return reinterpret_cast<const uint8_t*>(storage_.data());
    }

private:
    // std::vector<uint8_t>::resize value-initializes appended bytes, issuing a
    // memset before AppendLocked overwrites the whole span. This byte wrapper's
    // intentionally empty default constructor gives the vector valid objects
    // without touching their value; AppendLocked initializes every byte before
    // the span becomes visible to FlushFlatLocked.
    struct UninitializedByte {
        uint8_t value;
        UninitializedByte() noexcept {}  // NOLINT: deliberately uninitialized
    };
    static_assert(sizeof(UninitializedByte) == sizeof(uint8_t));
    static_assert(alignof(UninitializedByte) == alignof(uint8_t));
    MmapLargeVector<UninitializedByte> storage_;
};

struct WALBuffer {
    // Serialized entries awaiting a flush (wire format, see AppendLocked).
    WALByteBuffer flat;

    // Round-robin counter for memtable selection
    std::atomic<uint32_t> next_memtable_counter;

    // Accumulated statistics
    size_t total_bytes;
    size_t num_entries;

    // Mutex protecting buffer state (mutable so const methods can lock it)
    mutable std::mutex lock;

    WALBuffer(size_t num_memtables);
};

// Write-Ahead Log manager
// Handles batching, group commit, and durability
class WAL {
public:
    // Initialize WAL with configuration
    explicit WAL(const WALConfig& config, DiagnosticContext diagnostics = {});
    
    // Destructor: ensures all buffered writes are flushed
    ~WAL();
    
    // Add a key-value pair to the WAL
    // Uses group commit: first thread becomes leader, others join the batch
    // Returns:
    //   - memtable_index: which memtable this entry should go to (round-robin)
    //   - error: error code if write failed
    std::error_code Append(const uint8_t* key, size_t key_len,
                          const uint8_t* value, size_t value_len,
                          uint64_t sequence_number,
                          uint32_t& memtable_index);

    // Drainer append: identical serialization, but flushes WITHOUT fsync when
    // the buffer fills — the caller (the WAL drain thread) applies the group
    // fsync policy via FlushRaw(true) on its own interval. See
    // docs/wal_design.md for the durability contract.
    std::error_code AppendRaw(const uint8_t* key, size_t key_len,
                              const uint8_t* value, size_t value_len,
                              uint64_t sequence_number);

    // Batch form of AppendRaw for the drain thread. AppendRaw takes buffer_.lock
    // per entry, so draining N entries paid N lock/unlock pairs (1.4M/sec at
    // f20) even though the drainer is the only appender and already holds
    // Database::wal_mutex_ across its batch. BeginBatch() takes buffer_.lock
    // once for the whole run; AppendRawBatched() then appends without
    // re-locking. Serialization, flush thresholds, and the no-fsync policy are
    // identical to AppendRaw — only the lock granularity changes.
    //
    // Usage (lock order is wal_mutex_ -> buffer_.lock, matching FlushRaw, so it
    // cannot deadlock against the group-fsync path):
    //   auto batch = wal->BeginBatch();
    //   for (...) wal->AppendRawBatched(...);
    [[nodiscard]] std::unique_lock<std::mutex> BeginBatch();
    std::error_code AppendRawBatched(const uint8_t* key, size_t key_len,
                                     const uint8_t* value, size_t value_len,
                                     uint64_t sequence_number);
    // A complete preframed batch may span bounded ring cells. Only the drainer
    // calls this, under BeginBatch; no barrier/rotation may split the frame.
    std::error_code AppendFrameFragment(const uint8_t* bytes, size_t size,
                                        uint64_t first, uint64_t last, bool final);

    // Flush buffered bytes to the file; fsync iff fsync_now.
    std::error_code FlushRaw(bool fsync_now);
    // A failed append may have written an unknown prefix. Never replay its
    // serialization buffer on a later Flush/Close; retain the first failure.
    std::error_code RememberError(std::error_code error) noexcept {
        if (error) {
            int expected = 0;
            stream_error_.compare_exchange_strong(expected, error.value(), std::memory_order_acq_rel);
        }
        return std::error_code(stream_error_.load(std::memory_order_acquire), std::system_category());
    }
    std::shared_ptr<WalWritePipeline> SharedPipeline() const { return write_pipeline_; }

    // Return a duplicate descriptor for an asynchronous durability barrier.
    // The duplicate keeps the current WAL inode alive across rotation/close;
    // fsync on it has the same durability effect as fsync on wal_fd_.
    // Pool mode drains its write pipeline, but requires FlushRaw(false) first
    // if the serialization buffer is nonempty (EBUSY otherwise).
    // Returns -1 with errno set on publication failure or no live descriptor.
    int DuplicateFileDescriptor() const;
    // ---- Rotation without a drainer stall (see Database::WalDrainThreadMain) ----
    // Hand this file's write pipeline (buffers + worker threads) to the next
    // WAL without waiting for device I/O: the footer is appended and the
    // unwritten stage bytes are submitted as a final short block, so this
    // file's whole byte stream completes in pipeline order (before any later
    // barrier mark, hence durably before the successor's entries: a pool
    // fsync syncs the whole volume). Close() (on the retire helper) then only
    // waits for this file's blocks, fsyncs and closes, WITHOUT a pipeline and
    // off the drainer thread. This WAL keeps a shared reference to the
    // pipeline until it is closed.
    std::shared_ptr<WalWritePipeline> ReleasePipeline(std::error_code* error);
    // A pipeline released by the previous WAL; adopted (pointed at this file)
    // at the first flush instead of allocating a new one.
    void SetSparePipeline(std::shared_ptr<WalWritePipeline> pipeline);
    // Group-sync barrier preparation on the drainer: push the serialization
    // buffer into the pipeline; returns the completion mark the barrier thread
    // must wait for (WalWritePipeline::WaitCompleted) before it fsyncs. The
    // staged partial block is written synchronously ONLY when no block is in
    // flight (an idle device, nothing for the drainer to fall behind); while
    // blocks are in flight the stage fills to a full block within microseconds
    // and rides the next submission, so the drainer never issues device I/O
    // behind a loaded pipeline.
    std::error_code PublishForBarrier(uint64_t* mark, uint64_t* append_end = nullptr);
    int DuplicateFileDescriptorNoDrain() const;
    WalWritePipeline* Pipeline() const { return write_pipeline_.get(); }

    struct WritePipelineTotals {
        uint64_t submitted_blocks = 0;
        uint64_t completed_blocks = 0;
        uint64_t peak_active_writers = 0;
        uint64_t live_buffer_bytes = 0;
        uint64_t peak_buffer_bytes = 0;
        uint64_t errors = 0;
    };
    // Process totals for pool-WAL payload/workers only; no per-entry updates.
    static WritePipelineTotals GetWritePipelineTotals();

    // Force flush any buffered writes
    // Useful for shutdown or explicit durability
    std::error_code Flush();

    // Final lifecycle boundary; caller excludes concurrent appends, as for
    // destruction. Drains writes, persists the footer, and joins workers before
    // closing descriptors. Idempotent and returns any finalization failure.
    std::error_code Close();
    
    // Get current configuration
    const WALConfig& GetConfig() const { return config_; }
    
    // Get number of entries currently buffered
    size_t GetBufferedEntries() const;
    
    // Get total bytes currently buffered
    size_t GetBufferedBytes() const;
    
    // Get sequence number range for WAL file deletion logic
    // Returns (first_sequence, last_sequence) for the current WAL file
    std::pair<uint64_t, uint64_t> GetSequenceNumberRange() const;
    
    // Write footer with both first and last sequence numbers (call before closing WAL file)
    // Footer format: 16 bytes total (8 bytes first_seq, 8 bytes last_seq, both little-endian)
    std::error_code WriteFooter();
    
    // Static method to read sequence number range from a WAL file
    // Returns (first_seq, last_seq) or (0, 0) on error
    static std::pair<uint64_t, uint64_t> ReadSequenceNumberRange(const std::string& wal_file_path);

private:
    // Configuration
    DiagnosticOwner diagnostics_;
    WALConfig config_;
    
    // WAL buffer for batching
    WALBuffer buffer_;
    
    // File descriptor for WAL file
    int wal_fd_;
    const size_t max_transfer_bytes_;

    // Pool mode only: four concurrent 64KiB jobs and one 64KiB packing stage.
    // Explicit publication boundaries drain jobs and publish the exact partial
    // suffix. Directory mode keeps its existing write()/durability behavior.
    std::shared_ptr<WalWritePipeline> write_pipeline_;
    std::shared_ptr<WalWritePipeline> spare_pipeline_;
    bool pipeline_detached_ = false;   // released: footer/fsync go direct
    off_t retired_end_offset_ = 0;      // footer position after release
    bool footer_in_stream_ = false;     // footer already submitted through the pipeline
    std::shared_ptr<WalWritePipeline> retire_pipeline_; // blocks still in flight on wal_fd_
    // Detached only: wait until the pipeline has no block in flight on this file.
    std::error_code WaitRetiredBlocksLocked();
    void EncodeFooter(uint8_t* footer_buf) const;
    std::error_code pipeline_open_error_;
    std::atomic<int> stream_error_{0};
    bool closed_ = false;
    std::error_code close_error_;
    
    // ---- O_DIRECT WAL (AXIOM_WAL_DIRECT=1, default OFF) --------------------
    // WHY. This WAL is the only BUFFERED writer in the system (flush.cpp:120 and
    // compaction.cpp:315 both use O_DIRECT). Measured with fio on this device,
    // foreground 4KiB O_DIRECT reads x8 qd1 against equal write bandwidth:
    //     O_DIRECT 256K writes -> 12.2 reads/s lost per MiB/s
    //     BUFFERED  64K writes -> 156.6 reads/s lost per MiB/s   (12.8x worse)
    // At our 195-264 MiB/s WAL rate that predicts ~41k reads/s lost; ~31k observed.
    // sync_file_range smoothing was tried first and FAILED (no read gain, +67.9%
    // put p99.9, non-overlapping) -- which ruled out burst TIMING and left the
    // page-cache write path itself as the cause. Hence O_DIRECT.
    //
    // LAYOUT CHANGE, safe because nothing replays entries today (LoadWALMetadata
    // reads only an 8-byte header and a 16-byte footer; there is no entry-replay
    // loop anywhere in src/). Block 0 is reserved for the header: sequence number
    // in the first 8 bytes, zeros after. Data therefore starts at kDioBlock and
    // every bulk write is block-aligned in offset AND length.
    //
    // The trailing partial block is written PADDED and its offset is NOT advanced,
    // so the next flush rewrites that same block with more data. At most one block
    // is rewritten per flush.
    static constexpr size_t kDioBlock = 4096;   // multiple of any 512/4096 device
    bool dio_enabled_ = false;
    int meta_fd_ = -1;            // plain (non-O_DIRECT) fd for the 8-byte header ops,
                                  // which cannot satisfy O_DIRECT alignment
    off_t dio_pos_ = 0;           // file offset of the START of the current partial block
    std::vector<uint8_t> dio_tail_;   // bytes already in that partial block (< kDioBlock)
    uint8_t* dio_buf_ = nullptr;      // posix_memalign'd bounce buffer
    size_t dio_buf_cap_ = 0;
    // Append `data` through the O_DIRECT fd, maintaining dio_pos_/dio_tail_.
    std::error_code DioAppend(const uint8_t* data, size_t len);

    // Sequence number tracking for WAL file
    uint64_t first_sequence_number_;  // First sequence number in this WAL file (written in header)
    uint64_t last_sequence_number_;   // Last sequence number written (tracked in memory)
    bool header_written_;              // Whether we've written the header yet
    uint64_t stream_bytes_ = 0; // v3 bytes after the page-aligned file header
    std::error_code PadFramedBoundary();
    
    // Internal methods (buffer_.lock held by callers)
    // Serialize one entry into buffer_.flat:
    //   [seq: 8B little-endian][key_len varint][key][value_len varint][value]
    // The explicit per-entry sequence number (wire format v2) makes file order
    // independent of sequence order — required because the decoupled write
    // path can interleave entries slightly out of sequence, and replay must
    // resolve by seq, not position. The only current reader
    // (ReadSequenceNumberRange) parses header/footer only and is unaffected.
    std::error_code AppendLocked(const uint8_t* key, size_t key_len,
                                 const uint8_t* value, size_t value_len,
                                 uint64_t sequence_number, bool fsync_on_flush);
    std::error_code FlushFlatLocked(bool fsync_now, bool defer_pool_drain = false);
    std::error_code FlushFlatImpl(bool fsync_now, bool defer_pool_drain);
    std::error_code EnsureWritePipelineLocked();
    std::error_code SyncFile();
    std::error_code WriteHeader(uint64_t first_sequence_number);
    std::error_code OpenWALFile();
    std::error_code CloseWALFile();
};

} // namespace axiom

#endif // WAL_H
