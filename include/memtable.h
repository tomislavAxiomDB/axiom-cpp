#ifndef MEMTABLE_H
#define MEMTABLE_H

#include <cstdint>
#include <cstddef>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <memory>
#include "absl/container/btree_map.h"

// Define XXH_INLINE_ALL to use xxhash as header-only
#define XXH_INLINE_ALL
#include <xxh3.h>

namespace axiom {

// Custom hash function for std::vector<uint8_t> using xxHash (needed for unordered_map)
struct VectorHash {
    std::size_t operator()(const std::vector<uint8_t>& vec) const {
        if (vec.empty()) {
            return 0;
        }
        // Use XXH3_64bits for fast, high-quality hashing
        return static_cast<std::size_t>(XXH3_64bits(vec.data(), vec.size()));
    }
};

// Entry in memtable: value + sequence number for duplicate resolution
struct MemtableEntry {
    std::vector<uint8_t> value;
    uint64_t sequence_number;
    
    MemtableEntry() : sequence_number(0) {}
    MemtableEntry(const std::vector<uint8_t>& val, uint64_t seq) 
        : value(val), sequence_number(seq) {}
};

// TRLMap heap: stores key hashes for winner selection during flush
// Uses btree_set since all entries will have the same bucket_id (assigned during flush)

class Memtable {
public:
    explicit Memtable(size_t max_size = 64 * 1024 * 1024);
    ~Memtable();
    
    void Put(const uint8_t* key, size_t key_len,
             const uint8_t* value, size_t value_len,
             uint64_t sequence_number);
    
    bool Get(const uint8_t* key, size_t key_len,
             std::vector<uint8_t>& value_out) const;
    
    // Get read-only access to secondary buffer for flushing
    const absl::btree_map<std::vector<uint8_t>, MemtableEntry>& GetSecondaryBuffer() const;
    
    // Thread-safe size queries (read-only)
    size_t GetSize() const;
    size_t GetMaxSize() const;
    bool IsFull() const;

private:
    std::unordered_map<std::vector<uint8_t>, MemtableEntry, VectorHash> primary_buffer_;
    absl::btree_map<std::vector<uint8_t>, MemtableEntry> secondary_buffer_;
    size_t total_on_disk_size_;
    size_t max_memtable_size_;
    // Reader-writer lock: Put takes it exclusive (unordered_map insert can
    // REHASH — a concurrent unsynchronized find is UB and segfaulted under the
    // churn workload, the first test to read during writes); Get takes it
    // shared. Memory cost: one shared_mutex per memtable.
    mutable std::shared_mutex rw_lock_;
};

// Manages a set of memtables with round-robin selection
// Lifecycle: Creation → Loading (data insertion) → Locking → Flushing → Destruction
// The database manages active MemtableSet and queue of flushing ones
class MemtableSet {
public:
    // Initialize with num_memtables memtables, each with max_size limit
    MemtableSet(size_t num_memtables, size_t max_size = 64 * 1024 * 1024);
    
    ~MemtableSet();
    
    // Select an available memtable using round-robin, skipping full ones
    // Returns nullptr if all memtables are full or if set is locked
    // Thread-safe: uses atomic counter for lock-free selection
    Memtable* SelectMemtable();
    
    // Check if all memtables are full
    bool AreAllFull() const;
    
    // Get all memtables for flushing (call after locking)
    std::vector<Memtable*> GetMemtables() const;
    
    // Lock the set to prevent new writes (call before moving to flush queue)
    void Lock();
    
    // Check if set is locked
    bool IsLocked() const;
    
    // Get number of memtables in the set
    size_t GetCount() const;

private:
    std::vector<Memtable*> memtables_;
    std::atomic<size_t> round_robin_counter_;
    std::atomic<bool> is_locked_;
    size_t num_memtables_;
};

} // namespace axiom

#endif // MEMTABLE_H
