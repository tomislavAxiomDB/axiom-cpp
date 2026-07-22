#ifndef MEMTABLE_H
#define MEMTABLE_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <vector>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <memory>
#include "absl/container/flat_hash_map.h"

// Define XXH_INLINE_ALL to use xxhash as header-only
#define XXH_INLINE_ALL
#include <xxh3.h>

namespace axiom {

// A key or value viewed in place (bytes owned by the memtable arena, or by the
// caller for lookup probes). POD; compared byte-lexicographically with
// shorter-prefix-first, matching std::vector<uint8_t>'s ordering so SST runs
// keep the same key order as before.
struct MemSpan {
    const uint8_t* data = nullptr;
    uint32_t len = 0;

    bool operator==(const MemSpan& o) const {
        return len == o.len && (len == 0 || std::memcmp(data, o.data, len) == 0);
    }
};

inline bool MemSpanLess(const MemSpan& a, const MemSpan& b) {
    const uint32_t n = a.len < b.len ? a.len : b.len;
    const int c = n ? std::memcmp(a.data, b.data, n) : 0;
    if (c != 0) return c < 0;
    return a.len < b.len;
}

struct MemSpanHash {
    std::size_t operator()(const MemSpan& s) const {
        return s.len ? static_cast<std::size_t>(XXH3_64bits(s.data, s.len)) : 0;
    }
};

// Map payload: value bytes (arena-backed) + sequence number.
struct MemtableEntryRef {
    const uint8_t* value = nullptr;
    uint32_t value_len = 0;
    uint64_t sequence_number = 0;
};

// One record of a flush snapshot (key-sorted view of a memtable).
struct MemtableRecord {
    MemSpan key;
    MemSpan value;
    uint64_t sequence_number = 0;
};

// Bump arena: key/value bytes live here, allocated once per Put and freed
// wholesale with the memtable. No per-entry malloc, no node churn; spans into
// the arena are stable for the memtable's lifetime (slabs never move).
class MemtableArena {
public:
    explicit MemtableArena(size_t slab_size = 1u << 20) : slab_size_(slab_size) {}

    const uint8_t* Copy(const uint8_t* src, size_t n) {
        if (n == 0) return reinterpret_cast<const uint8_t*>(this);  // any stable non-null
        uint8_t* dst = Alloc(n);
        std::memcpy(dst, src, n);
        return dst;
    }
    size_t Used() const { return used_; }

private:
    uint8_t* Alloc(size_t n) {
        used_ += n;
        if (n > slab_size_ / 2) {  // oversized: dedicated slab, current slab untouched
            slabs_.emplace_back(new uint8_t[n]);
            return slabs_.back().get();
        }
        if (cur_ == nullptr || cur_used_ + n > slab_size_) {
            slabs_.emplace_back(new uint8_t[slab_size_]);
            cur_ = slabs_.back().get();
            cur_used_ = 0;
        }
        uint8_t* p = cur_ + cur_used_;
        cur_used_ += n;
        return p;
    }

    std::vector<std::unique_ptr<uint8_t[]>> slabs_;
    uint8_t* cur_ = nullptr;
    size_t cur_used_ = 0;
    size_t slab_size_;
    size_t used_ = 0;
};

class Memtable {
public:
    explicit Memtable(size_t max_size = 64 * 1024 * 1024);
    ~Memtable();

    void Put(const uint8_t* key, size_t key_len,
             const uint8_t* value, size_t value_len,
             uint64_t sequence_number);

    bool Get(const uint8_t* key, size_t key_len,
             std::vector<uint8_t>& value_out) const;

    // Key-sorted view for flushing. Spans point into the arena and stay valid
    // for the memtable's lifetime. Intended for rotated (locked) sets; takes
    // the shared lock so it is also safe against stray writers.
    std::vector<MemtableRecord> SnapshotSorted() const;

    // Thread-safe size queries (read-only)
    size_t GetSize() const;
    size_t GetMaxSize() const;
    bool IsFull() const;

private:
    // Single structure: flat (open-addressing) map keyed by arena spans.
    // Probes build a MemSpan over the caller's buffer — no copy on lookup.
    // Sorted iteration is produced on demand at flush (SnapshotSorted), off
    // the writer's critical path.
    absl::flat_hash_map<MemSpan, MemtableEntryRef, MemSpanHash> table_;
    MemtableArena arena_;
    size_t total_on_disk_size_ = 0;   // varint(klen)+key+varint(vlen)+value, updates replace
    size_t max_memtable_size_;
    // Put exclusive (rehash vs concurrent find is UB), Get/snapshot shared.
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
