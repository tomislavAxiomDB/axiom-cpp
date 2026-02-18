#ifndef WAL_H
#define WAL_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <system_error>

namespace axiom {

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
};

// WAL buffer structure for batching writes
struct WALBuffer {
    // Copies of key/value data (stored as byte vectors)
    std::vector<std::vector<uint8_t>> keys;
    std::vector<std::vector<uint8_t>> values;
    
    // Sequence numbers for tracking (not written to disk per entry)
    std::vector<uint64_t> sequence_numbers;
    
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
    explicit WAL(const WALConfig& config);
    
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
    
    // Force flush any buffered writes
    // Useful for shutdown or explicit durability
    std::error_code Flush();
    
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
    WALConfig config_;
    
    // WAL buffer for batching
    WALBuffer buffer_;
    
    // File descriptor for WAL file
    int wal_fd_;
    
    // Sequence number tracking for WAL file
    uint64_t first_sequence_number_;  // First sequence number in this WAL file (written in header)
    uint64_t last_sequence_number_;   // Last sequence number written (tracked in memory)
    bool header_written_;              // Whether we've written the header yet
    
    // Internal methods
    std::error_code FlushBuffer();
    std::error_code WriteEntry(const uint8_t* key, size_t key_len,
                              const uint8_t* value, size_t value_len);
    std::error_code WriteHeader(uint64_t first_sequence_number);
    size_t CalculateEntrySize(size_t key_len, size_t value_len) const;
    std::error_code OpenWALFile();
    void CloseWALFile();
};

} // namespace axiom

#endif // WAL_H

