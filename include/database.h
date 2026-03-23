#ifndef DATABASE_H
#define DATABASE_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <queue>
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
#include <unordered_map>
#include <filesystem>
#include <iostream>
#include <condition_variable>
#include "absl/container/btree_map.h"

namespace axiom {

// Configuration options for the database
struct DatabaseConfig {
    // Number of memtables per MemtableSet
    size_t num_memtables = 4;
    
    // Maximum size per memtable (default: 64 MiB)
    size_t max_memtable_size = 64 * 1024 * 1024;
    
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
    
    // Number of background compaction threads (used with flush threads for TRLMap persistence semaphore count)
    size_t num_compaction_threads = 0;
    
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
    int trlmap_value_bits = 8;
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
    
    // Get bucket IDs sorted by recency (newest first)
    // Returns vector of bucket_id strings, ordered from most recent to oldest
    std::vector<std::string> GetBucketsByRecency() const;

private:
    // Configuration
    DatabaseConfig config_;
    
    // Active MemtableSet (for writes)
    MemtableSet* active_memtable_set_;
    mutable std::mutex active_set_mutex_;
    
    // Queue of MemtableSets being flushed, paired with their WAL file paths
    std::queue<std::pair<MemtableSet*, std::string>> flush_queue_;
    mutable std::mutex flush_queue_mutex_;
    
    // Background flush threads
    std::vector<std::thread> flush_threads_;
    std::atomic<bool> shutdown_flag_;
    
    // Counter for in-flight flushes (incremented when popping from queue, decremented when flush completes)
    std::atomic<size_t> in_flight_flushes_;
    std::condition_variable flush_complete_cv_;
    mutable std::mutex flush_complete_mutex_;
    
    // Bucket ID allocator: bounded pool, marker-based recency, next-seq for L0
    std::unique_ptr<BucketIdAllocator> bucket_id_allocator_;

    // WAL for durability (one per active memtable set)
    std::unique_ptr<WAL> wal_;
    std::string current_wal_file_path_;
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
    mutable std::mutex bucket_metadata_mutex_;
    
    // TRLMap for key-to-bucket mapping (Temporally-Regenerative Lookahead map)
    // Default bitSpaceSize: 2^24 (16,777,216)
    std::unique_ptr<TRLMap> trl_map_;
    
    // Internal methods
    void EnsureActiveMemtableSet();
    void TriggerFlushIfNeeded();
    void FlushWorkerThread();
    void FlushMemtableSet(MemtableSet* memtable_set, const std::string& wal_file_path);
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

