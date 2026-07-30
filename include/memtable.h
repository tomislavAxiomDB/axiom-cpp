#ifndef MEMTABLE_H
#define MEMTABLE_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <vector>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <thread>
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
// Global slab recycler for memtable arenas. 1MB slabs cross glibc's mmap
// threshold, so allocating/freeing them per memtable generation costs an
// mmap/munmap pair each — and every munmap fires TLB-shootdown IPIs on all
// cores (measured ~18% of process cycles at 8 shards / 500k puts/s) while
// the churn balloons glibc free bins (1.36GB transient). Recycling makes
// slab turnover syscall-free in steady state. Retention is bounded (default
// one memtable-set budget; Database sets it from config) so idle RSS never
// exceeds what one live set would hold — pooled bytes are REAL residency
// and must stay inside the memory story, not hide from it.
class SlabPool {
public:
    static SlabPool& Instance() {
        static SlabPool pool;
        return pool;
    }
    void SetRetentionCap(size_t bytes) {
        std::lock_guard<std::mutex> lock(m_);
        cap_bytes_ = bytes;
    }
    // nullptr when empty for this size: caller allocates fresh.
    uint8_t* Get(size_t sz) {
        std::lock_guard<std::mutex> lock(m_);
        auto it = pool_.find(sz);
        if (it == pool_.end() || it->second.empty()) return nullptr;
        uint8_t* p = it->second.back();
        it->second.pop_back();
        held_bytes_ -= sz;
        return p;
    }
    // False when over the retention cap: caller frees.
    bool Put(uint8_t* p, size_t sz) {
        std::lock_guard<std::mutex> lock(m_);
        if (held_bytes_ + sz > cap_bytes_) return false;
        pool_[sz].push_back(p);
        held_bytes_ += sz;
        return true;
    }
    size_t HeldBytes() const {
        std::lock_guard<std::mutex> lock(m_);
        return held_bytes_;
    }

private:
    SlabPool() = default;
    mutable std::mutex m_;
    std::unordered_map<size_t, std::vector<uint8_t*>> pool_;
    size_t held_bytes_ = 0;
    size_t cap_bytes_ = 128u << 20;  // overwritten from config at DB start
};

class MemtableArena {
public:
    explicit MemtableArena(size_t slab_size = 1u << 20) : slab_size_(slab_size) {}
    ~MemtableArena() { ReleaseSlabs(); }

    // Return all slabs (standard ones recycle via SlabPool) and reset to
    // empty — the arena is reusable afterward. Used by Memtable::Reset for
    // whole-object recycling across set generations.
    void ReleaseSlabs() {
        for (auto& [p, sz] : slabs_) {
            // Standard slabs recycle; oversized (and over-cap) slabs free.
            if (sz != slab_size_ || !SlabPool::Instance().Put(p, sz)) {
                delete[] p;
            }
        }
        slabs_.clear();
        cur_ = nullptr;
        cur_used_ = 0;
        used_ = 0;
    }
    MemtableArena(const MemtableArena&) = delete;
    MemtableArena& operator=(const MemtableArena&) = delete;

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
            slabs_.emplace_back(new uint8_t[n], n);
            return slabs_.back().first;
        }
        if (cur_ == nullptr || cur_used_ + n > slab_size_) {
            uint8_t* slab = SlabPool::Instance().Get(slab_size_);
            if (slab == nullptr) slab = new uint8_t[slab_size_];
            slabs_.emplace_back(slab, slab_size_);
            cur_ = slab;
            cur_used_ = 0;
        }
        uint8_t* p = cur_ + cur_used_;
        cur_used_ += n;
        return p;
    }

    std::vector<std::pair<uint8_t*, size_t>> slabs_;
    uint8_t* cur_ = nullptr;
    size_t cur_used_ = 0;
    size_t slab_size_;
    size_t used_ = 0;
};

class Memtable;

// Recycler for whole Memtable objects across set generations. The slab pool
// stopped the ARENA churn, but each shard's flat_hash_map still freed and
// re-allocated its multi-MB backing array every rotation — at 8 shards and
// 700k+ puts/s that array churn left ~3-4 b/k of non-returnable heap
// fragmentation at 100M (measured 29.5 vs 15.5+pool expected). Recycling the
// object keeps the map's capacity alive across generations (absl clear()
// retains backing), so rotation allocates nothing. Retention capped in
// OBJECTS at one set's count (Database wires it from config).
class MemtablePool {
public:
    static MemtablePool& Instance() {
        static MemtablePool pool;
        return pool;
    }
    void SetCapCount(size_t n) {
        std::lock_guard<std::mutex> lock(m_);
        cap_ = n;
    }
    Memtable* Get() {
        std::lock_guard<std::mutex> lock(m_);
        if (pool_.empty()) return nullptr;
        Memtable* m = pool_.back();
        pool_.pop_back();
        return m;
    }
    bool Put(Memtable* m) {
        std::lock_guard<std::mutex> lock(m_);
        if (pool_.size() >= cap_) return false;
        pool_.push_back(m);
        return true;
    }

private:
    MemtablePool() = default;
    std::mutex m_;
    std::vector<Memtable*> pool_;
    size_t cap_ = 8;
};

class Memtable {
public:
    explicit Memtable(size_t max_size = 64 * 1024 * 1024);
    ~Memtable();

    // Recycle support: clear contents but KEEP the hash map's backing
    // capacity (absl clear() semantics); arena slabs return to the SlabPool.
    // Only called on dead sets (post-flush, post-publish) — no concurrent
    // users, the lock is taken for discipline.
    void Reset(size_t max_size);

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

    // Writer admission. Enter() is called while the caller still holds the
    // database's active_set_mutex_, so it is ordered against rotation: once
    // rotation holds that mutex, no new writer can enter this set.
    void WriterEnter() { inflight_writers_.fetch_add(1, std::memory_order_acq_rel); }
    void WriterLeave() { inflight_writers_.fetch_sub(1, std::memory_order_acq_rel); }
    // Called by rotation after Lock(), before the set is handed to the flush
    // queue. Terminates because Lock() + the held active_set_mutex_ prevent any
    // further entries; only already-selected writers remain, and each is a
    // single memtable store away from leaving.
    void DrainWriters() const {
        while (inflight_writers_.load(std::memory_order_acquire) != 0) {
#if defined(__x86_64__) || defined(__i386__)
            __builtin_ia32_pause();
#endif
        }
    }

    // Get number of memtables in the set
    size_t GetCount() const;

    // ── Reader registration (read-path convoy fix) ──────────────────────────
    //
    // Database::Get used to hold a GLOBAL exclusive mutex (active_set_mutex_,
    // and flush_queue_mutex_ for rotated sets) across its whole memtable scan.
    // Each probe takes that shard's rw_lock_ shared, so a Get could BLOCK on a
    // shard held exclusively by a Put *while still holding the global mutex* —
    // and every other Put then piled up behind it. Measured signature at 8
    // readers vs 0: futex 309k/s vs 10k/s, cpu-migrations 26k/s vs 264/s, with
    // BOTH cpu (5.06/8 cores) and disk (writes at 50% of achievable) idle, and
    // sustained writes down 44% (655k -> 364k).
    //
    // Fix: a Get snapshots the set pointers under the global lock, registers as
    // a reader, RELEASES the lock, and only then probes. Deletion drains
    // readers first, so the set (and the memtables it will return to
    // MemtablePool) cannot be recycled underneath a probe — which preserves
    // read inviolability: a key in flight to disk is never transiently
    // unfindable. Registration must happen while the global lock is held, so a
    // set can never be unregistered-and-deleted between the load and the
    // increment.
    void AddReader() const { readers_.fetch_add(1, std::memory_order_acquire); }
    void ReleaseReader() const { readers_.fetch_sub(1, std::memory_order_release); }
    // Called by the owner immediately before destruction, AFTER the set has been
    // unregistered from every collection a Get could find it through.
    void WaitForReaders() const {
        while (readers_.load(std::memory_order_acquire) != 0) {
            std::this_thread::yield();
        }
    }

private:
    std::vector<Memtable*> memtables_;
    std::atomic<size_t> round_robin_counter_;
    std::atomic<bool> is_locked_;
    // In-flight writers that have SELECTED a memtable from this set but have
    // not finished storing yet. Lock() only stops FUTURE selections; without
    // this drain, a writer that selected just before rotation stores into a
    // set that has already been sealed, queued and serialised to an SSTable --
    // the row is lost, Put still returns success, and because routes are built
    // from the flushed contents the index has no entry either, so
    // entries==disk-KVs still balances. MEASURED: ~7 lost rows per 20M insert
    // load (3.5e-7), and the window is only the few instructions between
    // selection and store, which is why any recompilation that shifts timing
    // changed the reproduction rate.
    std::atomic<uint32_t> inflight_writers_{0};
    size_t num_memtables_;
    mutable std::atomic<int> readers_{0};
};

} // namespace axiom

#endif // MEMTABLE_H
