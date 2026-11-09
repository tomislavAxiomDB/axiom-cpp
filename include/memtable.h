#ifndef MEMTABLE_H
#define MEMTABLE_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <algorithm>
#include <array>
#include <vector>
#include <mutex>
#include <shared_mutex>
#include "io_account.h"
#include <atomic>
#include <cstdlib>
#include <thread>
#include <memory>
#include <unordered_map>
#include <limits>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>
#include "absl/container/flat_hash_map.h"
#include "memtable_budget.h"
#include "mmap_large_allocator.h"
#include "byte_key_order.h"
#include "record_format.h"
#include "version_retention.h"
#include "range_tombstone_index.h"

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
    return detail::CompareKeyBytes(a.data, a.len, b.data, b.len) < 0;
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

// Immutable record published in a memtable slot. Its address is stable until
// the owning sealed memtable is recycled after flush and reader quiescence.
struct MemtableSlot {
    const uint8_t* key = nullptr;
    const uint8_t* value = nullptr;
    uint64_t sequence_number = 0;
    uint32_t hash_tag = 0;
    uint16_t key_len_code = 0;
    uint16_t value_len_code = 0;

    // The high unused type bit is an in-memory history anchor, never part of
    // a persisted record tag. Only that bit may change after publication.
    static constexpr uint64_t kHistoryAnchor = uint64_t{1} << 63;
    uint64_t sequence() const {
        return RecordSequence(__atomic_load_n(&sequence_number, __ATOMIC_RELAXED));
    }
    RecordType type() const {
        return RecordKind(__atomic_load_n(&sequence_number, __ATOMIC_RELAXED) & ~kHistoryAnchor);
    }
    bool history_anchor() const {
        return (__atomic_load_n(&sequence_number, __ATOMIC_RELAXED) & kHistoryAnchor) != 0;
    }
    void MarkHistoryAnchor() { __atomic_fetch_or(&sequence_number, kHistoryAnchor, __ATOMIC_RELAXED); }

    static constexpr uint16_t kExtendedLength = UINT16_MAX;

    static uint32_t DecodeLength(const uint8_t* data,
                                 uint16_t code) noexcept {
        if (code != kExtendedLength) return code;
        uint32_t length = 0;
        std::memcpy(&length, data - sizeof(length), sizeof(length));
        return length;
    }
    uint32_t key_len() const noexcept {
        return DecodeLength(key, key_len_code);
    }
    uint32_t value_len() const noexcept {
        return DecodeLength(value, value_len_code);
    }
};
static_assert(sizeof(MemtableSlot) == 32,
              "memtable slots must remain one 32-byte cache-line half");

// Key-sorted flush view. Keep only a pointer to the already-resident immutable
// slot: the old copied representation plus index and gather buffers occupied
// 84 B/entry during sorting. This representation occupies 8 B/entry.
struct MemtableRecord {
    const MemtableSlot* slot = nullptr;
    MemSpan key() const { return {slot->key, slot->key_len()}; }
    MemSpan value() const { return {slot->value, slot->value_len()}; }
    uint64_t sequence_number() const { return slot->sequence(); }
    RecordType type() const { return slot->type(); }
    uint64_t hash() const { return MemSpanHash{}(key()); }
};
struct MemtableSnapshot : MmapLargeVector<MemtableRecord> {
    using MmapLargeVector<MemtableRecord>::MmapLargeVector;
    // One offset per immutable shard, not per record. Prepared batches assign
    // their global range only when the whole set becomes readable.
    uint64_t sequence_base = 0;
    uint64_t Sequence(const MemtableRecord& record) const {
        return sequence_base + record.sequence_number();
    }
};
static_assert(sizeof(MemtableRecord) == sizeof(void*),
              "flush snapshot must remain pointer-sized");

// Bump arena: key/value bytes live here, allocated once per Put and freed
// wholesale with the memtable. No per-entry malloc, no node churn; spans into
// the arena are stable for the memtable's lifetime (slabs never move).
// Owner-scoped slab recycler for memtable arenas. 1MB slabs cross glibc's mmap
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
    SlabPool() = default;
    // Standalone memtables retain the historical default recycler. Database
    // generations always supply their own owner's pool explicitly.
    static SlabPool& Instance() {
        static SlabPool pool;
        return pool;
    }
    void SetRetentionCap(size_t bytes) {
        std::lock_guard<std::mutex> lock(m_);
        cap_bytes_ = bytes;
        if (held_bytes_ <= cap_bytes_) return;
        for (auto& [sz, slabs] : pool_) {
            while (!slabs.empty() && held_bytes_ > cap_bytes_) {
                uint8_t* p = slabs.back();
                slabs.pop_back();
                held_bytes_ -= sz;
                delete[] p;
            }
            if (held_bytes_ <= cap_bytes_) break;
        }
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
    // Retained slabs are owned here: free them when their owner's pool goes
    // away instead of leaving them for exit (LeakSanitizer reported each one).
    ~SlabPool() {
        for (auto& [sz, slabs] : pool_) {
            (void)sz;
            for (uint8_t* p : slabs) delete[] p;
        }
    }
private:
    mutable std::mutex m_;
    std::unordered_map<size_t, std::vector<uint8_t*>> pool_;
    size_t held_bytes_ = 0;
    size_t cap_bytes_ = 128u << 20;  // overwritten from config at DB start
};

class MemtableArena {
public:
    explicit MemtableArena(size_t slab_size = 1u << 20,
                           size_t extent_size = 0, SlabPool* recycler = nullptr)
        : slab_size_(slab_size), extent_size_(extent_size),
          recycler_(recycler ? recycler : &SlabPool::Instance()) {}
    ~MemtableArena() { ReleaseSlabs(); }
    SlabPool* Recycler() const { return recycler_; }

    // Return all slabs (standard ones recycle via SlabPool) and reset to
    // empty — the arena is reusable afterward. Used by Memtable::Reset for
    // whole-object recycling across set generations.
    void ReleaseSlabs() {
        if (extent_base_ != nullptr) {
            ::munmap(extent_base_, extent_mapping_size_);
            extent_base_ = nullptr;
            extent_mapping_size_ = 0;
            extent_committed_ = 0;
        }
        for (auto& [p, sz] : slabs_) {
            // Standard slabs recycle; oversized (and over-cap) slabs free.
            if (sz != slab_size_ || !recycler_->Put(p, sz)) {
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
    const uint8_t* CopyWithU32LengthPrefix(const uint8_t* src, size_t n) {
        if (n > UINT32_MAX || n > std::numeric_limits<size_t>::max() - 4)
            throw std::length_error("memtable payload exceeds uint32 length");
        uint8_t* allocation = Alloc(n + 4);
        const uint32_t length = static_cast<uint32_t>(n);
        std::memcpy(allocation, &length, sizeof(length));
        if (n != 0) std::memcpy(allocation + 4, src, n);
        return allocation + 4;
    }
    size_t Used() const { return used_; }
    struct Checkpoint {
        size_t slabs;
        uint8_t* current;
        size_t current_used;
        size_t used;
    };
    Checkpoint Save() const noexcept { return {slabs_.size(), cur_, cur_used_, used_}; }
    // Only unpublished allocations may be rewound, with the shard writer
    // lock held. Bounded extents retain their committed pages and their charge.
    void Rewind(const Checkpoint& saved) noexcept {
        while (slabs_.size() > saved.slabs) {
            delete[] slabs_.back().first;
            slabs_.pop_back();
        }
        cur_ = extent_size_ ? extent_base_ : saved.current;
        cur_used_ = saved.current_used;
        used_ = saved.used;
    }
    size_t AllocatedBytes() const {
        if (extent_size_ != 0) return extent_committed_;
        size_t total = 0;
        for (const auto& slab : slabs_) total += slab.second;
        return total;
    }
    size_t AdditionalAllocationBytes(size_t first, size_t second = 0) const {
        if (extent_size_ != 0) {
            if (first > extent_size_ - std::min(cur_used_, extent_size_) ||
                second > extent_size_ - std::min(cur_used_ + first,
                                                  extent_size_)) {
                return std::numeric_limits<size_t>::max();
            }
            const size_t page = PageSize();
            const size_t new_used = cur_used_ + first + second;
            const size_t new_committed = RoundUp(new_used, page);
            return new_committed > extent_committed_ ? new_committed - extent_committed_ : 0;
        }
        bool have_current = cur_ != nullptr;
        size_t current_used = cur_used_;
        size_t additional = 0;
        const auto account = [&](size_t n, bool& have, size_t& used,
                                 size_t& add) {
            if (n == 0) return;
            if (n > slab_size_ / 2) {
                add += n;
                return;
            }
            if (!have || used + n > slab_size_) {
                add += slab_size_;
                have = true;
                used = 0;
            }
            used += n;
        };
        account(first, have_current, current_used, additional);
        account(second, have_current, current_used, additional);
        return additional;
    }

private:
    static size_t PageSize() {
        static const size_t page = [] {
            const long value = ::sysconf(_SC_PAGESIZE);
            return value > 0 ? static_cast<size_t>(value) : size_t{4096};
        }();
        return page;
    }
    static size_t RoundUp(size_t value, size_t alignment) {
        if (value == 0) return 0;
        return ((value - 1) / alignment + 1) * alignment;
    }
    uint8_t* Alloc(size_t n) {
        used_ += n;
        if (extent_size_ != 0) {
            if (n > extent_size_ - std::min(cur_used_, extent_size_))
                throw std::bad_alloc();
            if (extent_base_ == nullptr) {
                extent_mapping_size_ = RoundUp(extent_size_, PageSize());
                void* mapping = ::mmap(nullptr, extent_mapping_size_,
                                       PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (mapping == MAP_FAILED) {
                    extent_mapping_size_ = 0;
                    throw std::bad_alloc();
                }
                NameAnonymousVma(mapping, extent_mapping_size_,
                                 "axiom-memtable-arena");
                extent_base_ = static_cast<uint8_t*>(mapping);
                cur_ = extent_base_;
            }
            uint8_t* p = extent_base_ + cur_used_;
            cur_used_ += n;
            extent_committed_ = std::max(extent_committed_, RoundUp(cur_used_, PageSize()));
            return p;
        }
        if (n > slab_size_ / 2) {  // oversized: dedicated slab, current slab untouched
            auto slab = std::make_unique<uint8_t[]>(n);
            slabs_.emplace_back(slab.get(), n);
            slab.release();
            return slabs_.back().first;
        }
        if (cur_ == nullptr || cur_used_ + n > slab_size_) {
            uint8_t* slab = recycler_->Get(slab_size_);
            if (slab == nullptr) slab = new uint8_t[slab_size_];
            std::unique_ptr<uint8_t[]> owner(slab);
            slabs_.emplace_back(slab, slab_size_);
            owner.release();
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
    size_t extent_size_ = 0;
    SlabPool* const recycler_; // borrowed; the set/bundle outlives this arena
    uint8_t* extent_base_ = nullptr;
    size_t extent_mapping_size_ = 0;
    size_t extent_committed_ = 0;
};

class Memtable;

// Recycler for whole Memtable objects across set generations. It retains the
// fixed slot array and record-block directory, but generation-owned payload and
// record blocks are shed before pooling. Retention is capped in OBJECTS at one
// set's count (Database wires it from config).
class MemtablePool {
public:
    explicit MemtablePool(SlabPool& slabs = SlabPool::Instance()) : slabs_(&slabs) {}
    struct MemoryStats {
        size_t objects = 0;
        size_t arena_used = 0;
        size_t arena_allocated = 0;
        size_t slot_array = 0;
        size_t record_blocks = 0;
        size_t record_directory = 0;
        size_t negative_filter = 0;
        size_t entries = 0;
        size_t TotalAllocated() const {
            return arena_allocated + slot_array + record_blocks +
                   record_directory + negative_filter;
        }
    };
    static MemtablePool& Instance() {
        static MemtablePool pool;
        return pool;
    }
    void SetCapCount(size_t n);
    Memtable* Get() {
        std::lock_guard<std::mutex> lock(m_);
        if (pool_.empty()) return nullptr;
        Memtable* m = pool_.back();
        pool_.pop_back();
        return m;
    }
    bool Put(Memtable* m);
    MemoryStats GetMemoryStats() const;

    // Pooled memtables are owned here and deleted with the pool. Their arenas
    // hand standard slabs back to SlabPool, so that pool must outlive this one.
    ~MemtablePool();
private:
    SlabPool* const slabs_;
    mutable std::mutex m_;
    std::vector<Memtable*> pool_;
    size_t cap_ = 8;
};

// Sets retain this bundle while readers/writers can still borrow their arenas.
// Pooled tables borrow only slabs, avoiding a bundle -> table -> bundle cycle.
// Member order keeps slabs alive while pooled Memtable destructors run.
struct MemtableRecyclers {
    SlabPool slabs;
    MemtablePool tables{slabs};
};

class Memtable {
    friend struct WriteStallTestPeer;
public:
    enum class PutResult { kInserted, kFull, kTooLarge, kBusy };
    // Record ids: zero is empty; records are published as record index + 1.
    using SlotId = uint32_t;
    struct MemoryUsage {
        size_t arena_used = 0;
        size_t arena_allocated = 0;
        size_t slot_array = 0;
        size_t record_blocks = 0;
        size_t record_directory = 0;
        size_t negative_filter = 0;
        size_t order_index = 0;
        // Admission-funded index bytes not yet allocated (OrderIndexReserveBytes).
        size_t order_index_reservation = 0;
        size_t range_tombstones = 0;
        size_t range_workspace_reservation = 0;
        size_t batch_append_state = 0;
        size_t flush_snapshot_reservation = 0;
        size_t flush_workspace_reservation = 0;
        size_t entries = 0;
        size_t TotalAllocated() const {
            return arena_allocated + slot_array + record_blocks +
                   record_directory + negative_filter + order_index + range_tombstones + batch_append_state;
        }
        size_t BudgetedBytes() const {
            return TotalAllocated() + flush_snapshot_reservation +
                   flush_workspace_reservation + range_workspace_reservation +
                   order_index_reservation;
        }
        MemoryUsage& operator+=(const MemoryUsage& o) {
            arena_used += o.arena_used;
            arena_allocated += o.arena_allocated;
            slot_array += o.slot_array;
            record_blocks += o.record_blocks;
            record_directory += o.record_directory;
            negative_filter += o.negative_filter;
            order_index += o.order_index;
            order_index_reservation += o.order_index_reservation;
            range_tombstones += o.range_tombstones;
            range_workspace_reservation += o.range_workspace_reservation;
            batch_append_state += o.batch_append_state;
            flush_snapshot_reservation += o.flush_snapshot_reservation;
            flush_workspace_reservation += o.flush_workspace_reservation;
            entries += o.entries;
            return *this;
        }
    };
    explicit Memtable(size_t max_size = 64 * 1024 * 1024,
                      size_t expected_entry_bytes = 32,
                      size_t max_resident_bytes = 0);
    ~Memtable();

    // Exact empty-shard admission cost for a row under the current fixed-slot
    // and 1 MiB arena geometry. Database checks this before WAL enqueue so a
    // row rejected by the hard cap can never become replay-only state.
    static size_t MinimumResidentBytesForEntry(size_t max_size,
                                               size_t expected_entry_bytes,
                                               size_t key_bytes,
                                               size_t value_bytes,
                                               bool bounded_extent = false);
    static size_t ArenaAllocationBytesForEntry(size_t key_bytes,
                                               size_t value_bytes,
                                               bool bounded_extent = false);

    // Recycle support: clear contents while keeping the fixed lookup arrays;
    // arena slabs return to the SlabPool.
    // Only called on dead sets (post-flush, post-publish) — no concurrent
    // users, the lock is taken for discipline.
    void Reset(size_t max_size, size_t expected_entry_bytes = 32,
               size_t max_resident_bytes = 0);

    // A dead set must not enter MemtablePool while still owning a generation's
    // payload and record blocks.  Keep only the fixed lookup structures that
    // are actually expensive/useful to reuse; arena slabs obey SlabPool's
    // single cap and records are rebuilt as the next generation fills.
    void PrepareForPool();

    // kFull means the physical-memory limit sealed this shard before the row
    // was published. The caller must rotate and retry the same WAL/sequence
    // record in the next generation. kTooLarge means even an otherwise-empty
    // shard cannot hold the row within the configured hard limit.
    PutResult Put(const uint8_t* key, size_t key_len,
                  const uint8_t* value, size_t value_len,
                  uint64_t sequence_number, RecordType type = RecordType::kPut);

    // The admission callback runs only with the write lock and sufficient
    // capacity, before modifying records. A false return publishes nothing.
    using TryAdmission = bool (*)(void*);
    PutResult TryPut(const uint8_t* key, size_t key_len,
                     const uint8_t* value, size_t value_len,
                     uint64_t sequence_number, RecordType type,
                     TryAdmission admission, void* context);

    // Prepare records directly in active shards without exposing their hash
    // heads or record-log length. Owns only an intrusive list of shard locks;
    // workspace is fixed per shard, with no allocation per batch or record.
    // The caller pins the active set. Concurrent appends may own disjoint
    // shards; a caller acquiring multiple shard locks excludes other appends.
    // Publish requires a database reader epoch and a reserved sequence range.
    class BatchAppend {
    public:
        BatchAppend() = default;
        ~BatchAppend();
        BatchAppend(const BatchAppend&) = delete;
        BatchAppend& operator=(const BatchAppend&) = delete;
        PutResult Prepare(Memtable& table, const uint8_t* key, size_t key_len,
                          const uint8_t* value, size_t value_len,
                          uint64_t ordinal, RecordType type, bool has_merges,
                          bool no_slowdown);
        void Publish(uint64_t sequence_base) noexcept;
    private:
        Memtable* head_ = nullptr;
        bool published_ = false;
    };

private:
    template<bool NoSlowdown>
    PutResult PutImpl(const uint8_t* key, size_t key_len,
                      const uint8_t* value, size_t value_len,
                      uint64_t sequence_number, RecordType type,
                      TryAdmission admission, void* context);
public:

    bool Get(const uint8_t* key, size_t key_len,
             std::vector<uint8_t>& value_out) const;

    // Same probe, but also reports the record's sequence number. REQUIRED for
    // correctness when one key can live in several memtables of the SAME set:
    // SelectMemtable assigns a sticky home shard PER WRITER THREAD (for rwlock
    // cache locality), not per key, so two threads updating one key write two
    // versions into two shards. Resolving that by shard index -- which is what
    // iterating memtables newest-index-first and returning the first hit does --
    // returns the older value whenever the newer write landed in a lower-indexed
    // shard. Demonstrated deterministically by --test-memtable-order: 64/64 stale
    // reads before this existed. The only correct discriminator is the sequence
    // number, so Get has to hand it back.
    bool GetWithSeq(const uint8_t* key, size_t key_len,
                    std::vector<uint8_t>& value_out, uint64_t& seq_out,
                    RecordType* type_out = nullptr) const;

    // Borrow an immutable latest record, including tombstones. The caller must
    // pin the table until it has consumed the bytes; Reset requires reader
    // quiescence. Recheck the slot before returning, as in FindLatestBatch.
    // This lets a reader select the winning shard/set before copying a value.
    // `hash` is MemSpanHash(key), reusable across all of those probes.
    const MemtableSlot* FindLatest(MemSpan key, uint64_t hash) const;

    // Sequence-only probe for conflict validation. The caller pins this table
    // and supplies MemSpanHash(key), reusable across writer-owned shards.
    // UINT64_MAX means absent; point deletions and merge operands are writes.
    uint64_t LatestSequence(MemSpan key, uint64_t hash) const;

    // Historical lookup within this pinned memtable. Reuses the existing
    // ordered record log; the latest-value hash probe remains unchanged.
    // A true result may be a tombstone, as with GetWithSeq.
    bool GetAtSequence(const uint8_t* key, size_t key_len, uint64_t read_sequence,
                       std::vector<uint8_t>& value_out, uint64_t& seq_out,
                       RecordType* type_out = nullptr) const;

    // The caller pins this table for every use of the borrowed records. Hashes
    // are MemSpanHash(keys[i]); scalar lookup and historical selection are
    // unchanged. Independent requested keys progress through the dependent
    // slot/directory/record/key loads together, with no persistent workspace.
    static constexpr size_t kLatestProbeBatch = 64;
    bool FindLatestBatch(const MemSpan* keys, const uint64_t* hashes, size_t count,
                         const MemtableSlot** results) const;

    // The production batch probe uses this allocation-free kernel. Accessors
    // also let correctness fixtures observe its actual load/recheck schedule.
    // An absent eligibility array admits every key. Zero count touches nothing;
    // invalid pointer/count arguments return false before touching outputs.
    template<class LoadSlot, class LookupRecord, class PrefetchSlot,
             class PrefetchRecordId, class PrefetchRecord, class PrefetchKey>
    static bool ProbeLatestBatch(const MemSpan* keys, const uint64_t* hashes,
                                 size_t count, size_t slot_mask,
                                 const bool* eligible, const MemtableSlot** results,
                                 LoadSlot&& load_slot, LookupRecord&& lookup_record,
                                 PrefetchSlot&& prefetch_slot,
                                 PrefetchRecordId&& prefetch_record_id,
                                 PrefetchRecord&& prefetch_record,
                                 PrefetchKey&& prefetch_key) {
        if (count == 0) return true;
        if (count > kLatestProbeBatch || !keys || !hashes || !results) return false;
        std::array<size_t, kLatestProbeBatch> slots;
        std::array<SlotId, kLatestProbeBatch> ids;
        std::array<const MemtableSlot*, kLatestProbeBatch> records;
        std::array<uint8_t, kLatestProbeBatch> active;
        size_t active_count = 0;
        for (size_t i = 0; i < count; ++i) {
            results[i] = nullptr;
            if (eligible && !eligible[i]) continue;
            slots[i] = hashes[i] & slot_mask;
            active[active_count++] = static_cast<uint8_t>(i);
            prefetch_slot(slots[i]);
        }
        while (active_count != 0) {
            size_t loaded = 0;
            for (size_t p = 0; p < active_count; ++p) {
                const size_t i = active[p];
                const SlotId id = load_slot(slots[i]);
                if (id == 0) continue;
                ids[i] = id;
                active[loaded++] = static_cast<uint8_t>(i);
                prefetch_record_id(id);
            }
            active_count = loaded;
            for (size_t p = 0; p < active_count; ++p) {
                const size_t i = active[p];
                records[i] = lookup_record(ids[i]);
                prefetch_record(records[i]);
            }
            for (size_t p = 0; p < active_count; ++p) {
                const auto* record = records[active[p]];
                if (record->key) prefetch_key(record->key);
            }
            size_t retry = 0;
            for (size_t p = 0; p < active_count; ++p) {
                const size_t i = active[p];
                const auto* record = records[i];
                const auto& key = keys[i];
                if (record->hash_tag == static_cast<uint32_t>(hashes[i]) &&
                    record->key_len() == key.len &&
                    (key.len == 0 || std::memcmp(record->key, key.data, key.len) == 0)) {
                    // A matching acquired record is immutable. Revalidate the
                    // same slot before returning it, retrying in place on a
                    // concurrent replacement just as the scalar probe does.
                    if (load_slot(slots[i]) == ids[i]) {
                        results[i] = record;
                        continue;
                    }
                } else {
                    slots[i] = (slots[i] + 1) & slot_mask;
                }
                active[retry++] = static_cast<uint8_t>(i);
                prefetch_slot(slots[i]);
            }
            active_count = retry;
        }
        return true;
    }

    // Only for a privately prepared, sealed set before any reader can acquire
    // it. This metadata remains immutable until reader quiescence and Reset.
    void SetSequenceBaseForPublication(uint64_t base) noexcept {
        if (history_read_before_ != UINT64_MAX)
            history_read_before_ = base + (history_read_before_ - sequence_base_);
        sequence_base_ = base;
    }
    uint64_t SequenceBase() const noexcept { return sequence_base_; }
    uint64_t Sequence(const MemtableSlot& record) const noexcept {
        return sequence_base_ + record.sequence();
    }

    // Private batch preparation only, before point construction/publication.
    // Ranges never occupy latest-point slots, so a later Put at a range's
    // begin cannot erase coverage of the rest of that interval.
    static std::optional<size_t> RangePreparationBytes(size_t count, size_t endpoints);
    size_t RangePreparationBudget() const;
    Status PrepareRangeTombstones(const RangeTombstoneViews& markers);
    const RangeTombstoneIndex& RangeTombstones() const { return range_tombstones_; }
    size_t RangeWorkspaceBytes() const { return range_workspace_bytes_; }
    std::optional<uint64_t> CoveringRangeSequence(Slice key,
                                                uint64_t before = UINT64_MAX) const {
        if (before <= sequence_base_) return std::nullopt;
        const auto relative = range_tombstones_.CoveringSequence(key, before - sequence_base_);
        return relative ? std::optional<uint64_t>(*relative + sequence_base_) : std::nullopt;
    }

    // Key-sorted view for flushing. Spans point into the arena and stay valid
    // for the memtable's lifetime. Intended for rotated (locked) sets; takes
    // the shared lock so it is also safe against stray writers.
    // Optional exact maximum over the captured live records, reduced while
    // collecting their existing snapshot pointers (no additional record pass).
    MemtableSnapshot SnapshotSorted(size_t* max_key_length = nullptr) const;
    // Called while a snapshot fence excludes later writes and all earlier
    // reservations have drained, before registering/releasing that snapshot.
    // Marks existing heads in place; later admission funds their history sort
    // inside the original resident limit. No record-sized side array is built.
    void ProtectSnapshotBoundary(uint64_t read_before);
    bool HasProtectedHistory() const {
        return history_protected_.load(std::memory_order_acquire);
    }
    bool HasMergeOperands() const { return has_merge_operands_.load(std::memory_order_acquire); }
    // Bounded tables sort only marked heads plus records after the first
    // protected boundary. Unbounded low-level callers may request all history.
    // Result order is key ascending, sequence descending, retaining only the
    // versions selected by this flush's immutable visibility plan.
    MemtableSnapshot SnapshotSortedWithHistory(const VersionRetention& retention,
                                              size_t* max_key_length = nullptr) const;

    // Thread-safe size queries (read-only)
    size_t GetSize() const;
    size_t GetMaxSize() const;
    size_t GetEntryCount() const;
    MemoryUsage GetMemoryUsage() const;
    std::optional<std::pair<uint64_t, uint64_t>> GetSequenceRange() const;
    bool IsFull() const;

    // ─── ORDERED SCAN VIEW: built by READERS, never by the write path ───
    //
    // WHY THIS SHAPE. The discarded range-scan branch maintained a compact
    // ordered index on every insert (bit-packed leaves, a delta, a rank
    // recompute under an exclusive shard lock on every scan) and load
    // throughput fell 12.4% (docs/range_scan_postmortem_2026-09-03.md). A
    // memtable's records are ALREADY an append log in insertion order: NewRecord
    // hands out record index rec_count_ and the extent is stable for the
    // memtable's lifetime. Order can therefore be derived lazily from that log
    // instead of maintained eagerly against it.
    //
    // MECHANISM. Completed 512-record blocks of the log are sorted by key into
    // small SlotId arrays, published as an immutable OrderIndexState (atomic
    // shared_ptr; readers copy the pointer, never lock), and merged when the
    // searches they cost have paid for the merge (MERGES below). Fresh pieces
    // contain only newly published records and are shared by later views. Below the existing build threshold, or when a builder is busy or
    // out of budget, the scan filters the captured unindexed tail. A reader
    // never waits for another builder and no write performs ordered maintenance.
    //
    // WRITE PATH COST. One plain release store of the published record count
    // per Put (published_records_). Nothing else. A database that never scans
    // never allocates or sorts anything here, so load-only throughput is
    // unchanged by construction rather than by measurement alone.
    //
    // MEMORY. 12 bytes per indexed record, allocated only once a scan runs on
    // this set, charged to the shard's resident limit so the hard pipeline
    // budget stays exact, and freed with the set. Per-config bound: it can never
    // exceed the memtable budget, and it does not scale with the database.
    // Record admission funds that charge (OrderIndexReserveBytes) for every
    // record it accepts, so the fresh pieces indexing the published log always
    // fit; without it writes filled the shard to its limit, every build was
    // refused and every scan filtered the whole log (5B YCSB E 2026-10-19:
    // 479,010 tail records per scan vs 73.6 on 09-20). It also funds one merge
    // output, which no merge exceeds (it holds at most every record), so no
    // merge waits for budget (12 more bytes per record).
    //
    // MERGES. Every search of a view (a scan positioning in it, a historical
    // point read) costs each run one binary search: SearchSteps(count) key
    // comparisons. Merging a run into its older neighbour costs one pass,
    // MergeSteps comparisons. A run merges into its older neighbour once the
    // searches it has cost reach that merge's cost; the merged run keeps the
    // older run's account. No merge is done before searches have paid for it,
    // and a run that keeps being searched never costs more than its merge
    // before it merges. A view searched far more often than it grows converges
    // to one run (1B YCSB E: 1,785 memtable cursors per scan under fixed-fanout
    // geometric merges, 41.6 on 09-20 when every build consolidated, uncharged);
    // a view that grows far faster than it is searched does no merge work.
    // Both costs are counted in the same key comparisons: there is no fanout,
    // size class or threshold.
    //
    // VISIBILITY. A record is published for readers when its slot id has been
    // release-stored AND published_records_ has been release-stored past its
    // index. A scan reads PublishedRecordCount() first, then only records below
    // that count, so it never observes a half-constructed record. Superseded
    // versions stay in the log; the merge above resolves duplicates by
    // sequence number exactly as Get does within a set.
    static constexpr size_t kOrderBlockRecords = 512;
    // Scan-side CPU (2026-09-06, 1B Workload E at 150K scans/s, 30 cores): 27%
    // of all cycles were memtable order-index probing -- 245 cursors per scan
    // for 0.03 records, and 61M index rebuilds over 100M scans because every
    // scan that saw a new insert rebuilt. Two reader-side rules fix that
    // without touching the write path:
    //  * a build is skipped while fewer than kOrderBuildMinRecords records are
    //    unindexed (the scan's linear tail filter covers them);
    //  * runs merge only once their searches have paid for it (MERGES above),
    //    sharing old pieces instead of recopying the whole prefix per build.
    static constexpr size_t kOrderBuildMinRecords = 8;
    // One index entry: the key's first eight bytes (big-endian, zero padded)
    // beside the record id. Searching and merging compare the inline prefix
    // and touch the 32-byte record only on a prefix tie, so a lower_bound over
    // a run is a handful of contiguous 12-byte loads instead of a pointer
    // chase per compare (measured: pointer-chasing searches made the memtable
    // side of a scan ~3 ms of CPU at 10M records). Zero padding can only
    // create ties that the full compare resolves; it never inverts the order.
    struct __attribute__((packed)) OrderEntry {
        uint64_t prefix;
        SlotId id;
    };
    static_assert(sizeof(OrderEntry) == 12, "OrderEntry must stay 12 bytes");
    static uint64_t KeyPrefix(const uint8_t* key, uint32_t len) {
        uint64_t p = 0;
        const uint32_t n = len < 8 ? len : 8;
        for (uint32_t i = 0; i < n; ++i) p |= static_cast<uint64_t>(key[i]) << (56 - 8 * i);
        return p;
    }
    struct OrderRun {
        std::shared_ptr<OrderEntry[]> entries;  // sorted by (key asc, sequence desc)
        uint32_t count = 0;
        uint32_t first_index = 0;   // covers record indices [first_index, first_index + count)
        // Key comparisons searches have spent in this run (and in the older
        // runs it absorbed) since its oldest piece was published.
        uint64_t search_cost = 0;
    };
    // Binary search of a run: comparisons std::lower_bound makes over `count`.
    static uint64_t SearchSteps(size_t count) {
        return count == 0 ? 0 : 64 - static_cast<uint64_t>(__builtin_clzll(count));
    }
    // Merging two runs: one comparison per entry written.
    static uint64_t MergeSteps(size_t older, size_t younger) { return older + younger; }
    // Charge live index arrays, merge outputs and views retained by other
    // readers. The shared accounting owner survives every allocated view.
    template<class T> class OrderAllocator {
    public:
        using value_type = T;
        explicit OrderAllocator(Memtable* owner)
            : owner_(owner), bytes_(owner->order_index_bytes_) {}
        template<class U> OrderAllocator(const OrderAllocator<U>& other)
            : owner_(other.owner_), bytes_(other.bytes_) {}
        T* allocate(size_t count) {
            if (count > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
            const size_t bytes = count * sizeof(T);
            owner_->ReserveOrderIndexBytes(bytes);
            try { return std::allocator<T>{}.allocate(count); }
            catch (...) { bytes_->fetch_sub(bytes, std::memory_order_relaxed); throw; }
        }
        void deallocate(T* memory, size_t count) noexcept {
            std::allocator<T>{}.deallocate(memory, count);
            bytes_->fetch_sub(count * sizeof(T), std::memory_order_relaxed);
        }
        template<class U> bool operator==(const OrderAllocator<U>& other) const {
            return bytes_ == other.bytes_;
        }
        template<class U> bool operator!=(const OrderAllocator<U>& other) const {
            return !(*this == other);
        }
    private:
        template<class> friend class OrderAllocator;
        Memtable* owner_;
        std::shared_ptr<std::atomic<size_t>> bytes_;
    };
    struct OrderIndexState {
        explicit OrderIndexState(Memtable* owner) : runs(OrderAllocator<OrderRun>(owner)) {}
        std::vector<OrderRun, OrderAllocator<OrderRun>> runs; // contiguous from record 0
        size_t indexed_records = 0;      // records [0, indexed_records) are inside runs
        size_t bytes = 0;                // sum of run array bytes
        // Search count (OrderSearches) at which the cheapest merge is paid for.
        uint64_t merge_at_searches = UINT64_MAX;
    };
    // Searches of this memtable's view: scans of its set plus its own
    // historical point reads. Callers count before they search.
    void CountOrderSearch() const { own_searches_.fetch_add(1, std::memory_order_relaxed); }
    uint64_t OrderSearches() const {
        const auto* set = set_searches_.load(std::memory_order_acquire);
        return own_searches_.load(std::memory_order_relaxed) +
               (set ? set->load(std::memory_order_relaxed) : 0);
    }
    void SetSetSearchCounter(const std::atomic<uint64_t>* counter) {
        set_searches_.store(counter, std::memory_order_release);
    }
    size_t PublishedRecordCount() const {
        return published_records_.load(std::memory_order_acquire);
    }
    // Record by log index; the caller must have observed PublishedRecordCount()
    // > index. Its key/value/sequence are immutable.
    const MemtableSlot* RecordAtIndex(size_t index) const {
        return RecordForId(static_cast<SlotId>(index + 1));
    }
    // Returns the ordered view covering the first `published_records` records
    // if this call could build (or they were already indexed). May return a
    // state covering fewer records (another scan holds the builder lock) or
    // null (nothing indexed yet); the caller filters [indexed_records,
    // published_records) linearly. Never blocks on another builder. Each call
    // that extends the index sorts only the records added since the previous
    // build. Immutable pieces merge only into a larger geometric size class.
    // force: build even below kOrderBuildMinRecords (immutable sets, whose
    // records are final, index everything once).
    std::shared_ptr<const OrderIndexState> OrderIndex(size_t published_records,
                                                      bool force = false, bool allow_build = true);
    // Number of builds that extended an ordered view (diagnostic).
    static uint64_t OrderIndexBuilds() {
        return OrderIndexBuildCounter().load(std::memory_order_relaxed);
    }
    // Geometric merges done and refused by the resident budget (diagnostic).
    static uint64_t OrderIndexMerges() {
        return OrderIndexMergeCounter().load(std::memory_order_relaxed);
    }
    static uint64_t OrderIndexMergeRefusals() {
        return OrderIndexMergeRefusalCounter().load(std::memory_order_relaxed);
    }
    // Order for the sorted runs: key ascending, then sequence DESCENDING. A
    // superseded version stays in the log beside its replacement; putting the
    // newest first means a cursor's head is always the version that must win,
    // and every later same-key entry is a duplicate the merge skips. Without
    // the tie-break the heap could emit an old version while the new one was
    // still behind it in the same cursor (caught by test_database_scan).
    bool EntryLess(const OrderEntry& a, const OrderEntry& b) const {
        if (a.prefix != b.prefix) return a.prefix < b.prefix;
        const MemSlot* ra = RecordForId(a.id);
        const MemSlot* rb = RecordForId(b.id);
        const MemSpan ka{ra->key, ra->key_len()};
        const MemSpan kb{rb->key, rb->key_len()};
        if (MemSpanLess(ka, kb)) return true;
        if (MemSpanLess(kb, ka)) return false;
        return ra->sequence() > rb->sequence();
    }
    // entry.key < probe, for lower_bound.
    bool EntryKeyBelow(const OrderEntry& e, uint64_t probe_prefix,
                       const MemSpan& probe) const {
        if (e.prefix != probe_prefix) return e.prefix < probe_prefix;
        const MemSlot* r = RecordForId(e.id);
        return MemSpanLess(MemSpan{r->key, r->key_len()}, probe);
    }
    OrderEntry EntryFor(size_t index) const {
        const MemSlot* r = RecordForId(static_cast<SlotId>(index + 1));
        return OrderEntry{KeyPrefix(r->key, r->key_len()),
                          static_cast<SlotId>(index + 1)};
    }

private:
    // ─── LOCK-FREE READS ───
    //
    // MEASURED (1dc2716, bench/results/split.log). A Get probes EVERY shard of
    // EVERY live set because writers are sticky per shard but a key can land in
    // any shard -- ~30 probes per Get. That fanout was 79-85% of the previously
    // unattributed Get prefix:
    //   w/s        prefix  probe   probe/prefix   per M puts/s
    //   1,942,117  50.9us  43.4us      85%           22.3
    //   1,486,050  41.5us  34.6us      83%           23.3
    //   1,108,084  25.1us  19.8us      79%           17.9
    // and of that 43.4us, mtlock accounts for ~27us as BLOCKED (1.11 of 1.79
    // thread-s/s) with ~16us the probe work itself. The global set-list locks are
    // innocent at <1.5us each (~6%). Three other explanations were measured and
    // refuted first: the absl rehash (pre-sizing left it flat, tail worse), the
    // exclusive active_set_mutex_ acquisition (converting it cost 6.4% of churn),
    // and CPU/lock cycles (perf: whole read path 2.8%, which cannot see a blocked
    // thread -- the blocked time was in mtlock all along).
    //
    // The shards exist for WRITER cache locality (sticky home shard; global
    // round-robin cost ~50% of cycles in coherence traffic) so they must stay,
    // and key-based placement was tried and cost 3.2x on writes. What CAN go is
    // the reader's need to take a lock at all:
    //   - the slot array is PRE-SIZED from the shard's byte budget and never
    //     grows, so no rehash can ever move an entry under a reader;
    //   - records live in the arena and are IMMUTABLE once written;
    //   - a writer publishes a record with ONE release-store of its pointer, so a
    //     reader's acquire-load sees either the previous record or the complete
    //     new one, never a torn intermediate;
    //   - writers keep rw_lock_ exclusively, so they still serialise against each
    //     other and the write path is unchanged.
    // Updates allocate a fresh record and store over the slot; the superseded one
    // stays dead in the arena until Reset, which matches the existing
    // "updates replace" accounting (the arena is bulk-freed).
    using MemSlot = MemtableSlot;
    // Each shard still owns a disjoint, fixed power-of-two lookup array. A
    // hard-budget set can supply these arrays from one allocation, whose
    // lifetime encloses every shard, instead of serial mmap/prctl pairs in
    // the global writer-rotation critical section. Standalone/recycled
    // memtables retain their independent storage.
    friend class MemtableSet;
    friend class MemtablePool;
    friend struct MemtableSlotStorageTestPeer;
    friend struct DatabaseSnapshotTestPeer;
    Memtable(size_t max_size, size_t expected_entry_bytes,
             size_t max_resident_bytes, std::atomic<SlotId>* set_slots,
             SlabPool* recycler);
    struct SlotView {
        std::atomic<SlotId>* pointer = nullptr;
        size_t count = 0;
        std::atomic<SlotId>* begin() const { return pointer; }
        std::atomic<SlotId>* end() const { return pointer + count; }
        size_t size() const { return count; }
        size_t capacity() const { return count; }
        std::atomic<SlotId>& operator[](size_t i) const { return pointer[i]; }
    };
    MmapLargeVector<std::atomic<SlotId>> owned_slots_;
    SlotView slots_;
    size_t slot_mask_ = 0;
    size_t entries_ = 0;            // occupancy; guarded by rw_lock_ like the table was
    uint64_t sequence_base_ = 0;
    RangeTombstoneIndex range_tombstones_;
    size_t range_workspace_bytes_ = 0;

    // Records live in one demand-paged extent per generation.  They cannot share
    // the byte arena (its raw byte offsets need not be MemSlot-aligned), and a
    // lock-free reader requires every published address to remain stable.  The
    // former vector of 160 KiB blocks satisfied stability but created hundreds
    // of allocator/mmap lifetimes per generation.  A single virtual extent keeps
    // the same block-directory publication protocol while committing pages only
    // as records are constructed; Reset returns it with one munmap.
    static constexpr size_t kRecordsPerBlock = 4096;
    static constexpr size_t kRecordAdmissionSlack = 64;
    MemSlot* record_extent_ = nullptr;
    size_t record_extent_bytes_ = 0;
    // Readers use this fixed directory rather than consulting mutable writer
    // state. It is sized at construction and publishes each extent block before
    // a slot can name a record in that block.
    std::unique_ptr<std::atomic<MemSlot*>[]> rec_block_index_;
    size_t rec_block_capacity_ = 0;
    size_t rec_count_ = 0;
    size_t allocated_record_blocks_ = 0;
    struct BatchAppendState {
        MemtableArena::Checkpoint arena{};
        Memtable* next = nullptr;
        size_t first_record = 0;
        size_t logical_bytes = 0;
        bool was_exhausted = false;
        bool has_merges = false;
    } batch_append_;
    size_t history_first_record_ = SIZE_MAX;
    size_t history_head_count_ = 0;
    uint64_t history_read_before_ = UINT64_MAX;
    std::atomic<bool> history_protected_{false};
    std::atomic<bool> has_merge_operands_{false};
    void ProtectHistoryLocked(uint64_t read_before);
    size_t SnapshotCandidateCountLocked() const {
        return history_first_record_ == SIZE_MAX ? entries_ :
            history_head_count_ + rec_count_ - history_first_record_;
    }
    size_t max_record_count_ = 0;
    bool prepared_for_pool_ = false;
    size_t RecordBlockCount() const {
        return (rec_count_ + kRecordsPerBlock - 1) / kRecordsPerBlock;
    }
    size_t RecordAllocatedBytes() const {
        return allocated_record_blocks_ * kRecordsPerBlock * sizeof(MemSlot);
    }
    void ReleaseRecordExtent() noexcept {
        if (record_extent_ != nullptr) {
            (void)::munmap(record_extent_, record_extent_bytes_);
            record_extent_ = nullptr;
            record_extent_bytes_ = 0;
        }
        allocated_record_blocks_ = 0;
    }
    std::pair<MemSlot*, SlotId> NewRecord() {
        const size_t block = rec_count_ / kRecordsPerBlock;
        const size_t offset = rec_count_ % kRecordsPerBlock;
        if (record_extent_ == nullptr) {
            record_extent_bytes_ =
                rec_block_capacity_ * kRecordsPerBlock * sizeof(MemSlot);
            void* p = ::mmap(nullptr, record_extent_bytes_,
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED) {
                record_extent_bytes_ = 0;
                throw std::bad_alloc();
            }
            NameAnonymousVma(p, record_extent_bytes_,
                             "axiom-memtable-records");
            record_extent_ = static_cast<MemSlot*>(p);
        }
        if (offset == 0) {
            rec_block_index_[block].store(
                record_extent_ + block * kRecordsPerBlock,
                                          std::memory_order_release);
        }
        MemSlot* record = record_extent_ + rec_count_;
        ::new (static_cast<void*>(record)) MemSlot{};
        allocated_record_blocks_ = std::max(allocated_record_blocks_, block + 1);
        const SlotId id = static_cast<SlotId>(++rec_count_);
        return {record, id};
    }
    size_t ResidentBytesLocked() const {
        return sizeof(BatchAppendState) + arena_.AllocatedBytes() +
               slots_.capacity() * sizeof(slots_[0]) +
               RecordAllocatedBytes() +
               rec_block_capacity_ * sizeof(std::atomic<MemSlot*>) +
               nf_words_ * sizeof(std::atomic<uint64_t>) +
               order_index_bytes_->load(std::memory_order_relaxed) +
               (range_tombstones_.empty() ? 0 : range_tombstones_.RequestedBytes());
    }
    // Ordered scan view state (see OrderIndex above). order_state_ is read
    // with atomic_load and replaced with atomic_store; builders serialise on
    // order_build_mutex_ by try-lock only.
    std::atomic<size_t> published_records_{0};
    std::shared_ptr<const OrderIndexState> order_state_;
    std::mutex order_build_mutex_;
    // Search accounting (see MERGES): the owning set's scan count, this
    // memtable's own point-read searches, and the total at the last build
    // (guarded by order_build_mutex_).
    std::atomic<const std::atomic<uint64_t>*> set_searches_{nullptr};
    mutable std::atomic<uint64_t> own_searches_{0};
    uint64_t order_searches_seen_ = 0;
    std::shared_ptr<std::atomic<size_t>> order_index_bytes_ =
        std::make_shared<std::atomic<size_t>>(0);
    void ReserveOrderIndexBytes(size_t bytes) {
        // Serialize admission with record/arena growth. Flush workspace stays
        // funded even while builders and retained index versions overlap.
        std::unique_lock<std::shared_mutex> lock(rw_lock_);
        if (!OrderIndexBytesFitLocked(bytes)) throw std::bad_alloc();
        order_index_bytes_->fetch_add(bytes, std::memory_order_relaxed);
    }
    bool OrderIndexBytesFitLocked(size_t bytes) const {
        const size_t used = ResidentBytesLocked() + range_workspace_bytes_ +
                           SnapshotCandidateCountLocked() * sizeof(MemtableRecord);
        return !max_resident_bytes_ ||
               (used <= max_resident_bytes_ && bytes <= max_resident_bytes_ - used);
    }
    // Index bytes admission funds for `records` log records: what the design
    // charges for their index, including the geometric merges that keep it at
    // O(log N) runs. One entry per record; for each fresh piece (one per
    // complete block, plus a final piece) its array's shared_ptr control block
    // (counts, pointer, deleter, allocator) and its slot in both the published
    // and the next state's run vector; the two states
    // themselves (allocate_shared control block, state, allocator); and one
    // merge output, which no merge exceeds (it holds at most every record).
    // Without the merge output a full shard refused every merge and kept one
    // run per 512-record piece (1B YCSB E 2026-10-19: 1,785 memtable cursors
    // per scan vs 41.6 on 09-20).
    static constexpr size_t kOrderSharedControlBytes =
        2 * sizeof(void*) + sizeof(void*) + 2 * sizeof(OrderAllocator<char>) + sizeof(size_t);
    static size_t OrderIndexReserveBytes(size_t records) {
        const size_t pieces = (records + kOrderBlockRecords - 1) / kOrderBlockRecords + 1;
        const size_t state = kOrderSharedControlBytes + sizeof(OrderIndexState);
        const size_t per_piece = 2 * sizeof(OrderRun) + kOrderSharedControlBytes;
        return 2 * records * sizeof(OrderEntry) + pieces * per_piece + 2 * state;
    }
    // Resident bytes with the index charged at what is allocated now or what
    // admission funds for `records`, whichever is larger (views retained by
    // other readers can exceed the funded index).
    size_t AdmissionResidentBytesLocked(size_t records) const {
        const size_t allocated = order_index_bytes_->load(std::memory_order_relaxed);
        return ResidentBytesLocked() - allocated +
               std::max(allocated, OrderIndexReserveBytes(records));
    }
    // A builder asks before a geometric merge instead of letting the charged
    // allocator throw. Admission funds one merge output beside the fresh
    // pieces, so a merge fits unless readers still retain superseded views
    // beyond the funded index; those are released when the readers finish, and
    // a later build retries.
    bool OrderIndexBytesFit(size_t bytes) const {
        std::shared_lock<std::shared_mutex> lock(rw_lock_);
        return OrderIndexBytesFitLocked(bytes);
    }
    static std::atomic<uint64_t>& OrderIndexBuildCounter() {
        static std::atomic<uint64_t> v{0};
        return v;
    }
    static std::atomic<uint64_t>& OrderIndexMergeCounter() {
        static std::atomic<uint64_t> v{0};
        return v;
    }
    static std::atomic<uint64_t>& OrderIndexMergeRefusalCounter() {
        static std::atomic<uint64_t> v{0};
        return v;
    }
    void ResetOrderIndexLocked() {
        set_searches_.store(nullptr, std::memory_order_release);
        own_searches_.store(0, std::memory_order_relaxed);
        order_searches_seen_ = 0;
        std::atomic_store_explicit(
            &order_state_, std::shared_ptr<const OrderIndexState>{},
            std::memory_order_release);
        published_records_.store(0, std::memory_order_release);
    }
    bool WouldExceedResidentLimit(bool new_key, size_t key_bytes,
                                  size_t value_bytes) const {
        if (max_resident_bytes_ == 0) return false;
        const size_t record_growth =
            (rec_count_ / kRecordsPerBlock >= allocated_record_blocks_)
                ? kRecordsPerBlock * sizeof(MemSlot)
                : 0;
        // Charge actual admitted candidates, including overwrites after a
        // protected snapshot. This changes neither the resident limit nor the
        // head-only allowance of a table which has never needed history.
        const size_t snapshot_bytes = (SnapshotCandidateCountLocked() +
            (history_first_record_ != SIZE_MAX || new_key ? 1 : 0)) * sizeof(MemtableRecord);
        const size_t stored_key_bytes = new_key
            ? StoredPayloadAllocationBytes(key_bytes) : 0;
        const size_t stored_value_bytes =
            StoredPayloadAllocationBytes(value_bytes);
        if (stored_key_bytes == std::numeric_limits<size_t>::max() ||
            stored_value_bytes == std::numeric_limits<size_t>::max()) {
            return true;
        }
        const size_t arena_growth = arena_.AdditionalAllocationBytes(
            stored_key_bytes, stored_value_bytes);
        if (arena_growth == std::numeric_limits<size_t>::max()) return true;
        return AdmissionResidentBytesLocked(rec_count_ + 1) + record_growth + arena_growth +
                   snapshot_bytes + range_workspace_bytes_ > max_resident_bytes_;
    }
    static size_t StoredPayloadAllocationBytes(size_t bytes) {
        if (bytes > UINT32_MAX)
            return std::numeric_limits<size_t>::max();
        if (bytes < MemtableSlot::kExtendedLength) return bytes;
        if (bytes > std::numeric_limits<size_t>::max() - 4)
            return std::numeric_limits<size_t>::max();
        return bytes + 4;
    }
    void PublishFullnessLocked();
    const MemSlot* RecordForId(SlotId id) const {
        const size_t index = static_cast<size_t>(id - 1);
        MemSlot* block = rec_block_index_[index / kRecordsPerBlock].load(
            std::memory_order_acquire);
        return &block[index % kRecordsPerBlock];
    }
    // Linear probing with no deletion, so a null slot terminates a probe chain.
    // Occupancy must stay well under capacity or probe chains lengthen; IsFull()
    // trips on this as well as on bytes, and an early rotation is harmless.
    static constexpr double kMaxLoad = 0.7;
    MemtableArena arena_;
    size_t total_on_disk_size_ = 0;   // varint(klen)+key+varint(vlen)+value, updates replace
    size_t max_memtable_size_;
    size_t max_resident_bytes_ = 0;
    std::atomic<bool> full_{false};
    std::atomic<bool> allocation_exhausted_{false};
    std::atomic<uint64_t> min_sequence_{UINT64_MAX};
    std::atomic<uint64_t> max_sequence_{0};
    // Put exclusive (rehash vs concurrent find is UB), Get/snapshot shared.
    mutable std::shared_mutex rw_lock_;

    // ─── LOCK-FREE NEGATIVE FILTER ───
    //
    // MEASURED PROBLEM. Writers are pinned to a sticky home shard, so a key can
    // land in ANY shard and a Get must probe every memtable of every live set.
    // That was 1.47-2.03M shared lock acquisitions/s for 45-59k gets/s -- about
    // 30 locks per Get -- of which 1.2-4.6% blocked. At ~10us for a futex
    // sleep/wake that is ~1.2 cores, matching the 18.4% of CPU a perf profile put
    // in locks and wakeups (pthread_rwlock_unlock 5.86%, try_to_wake_up 4.09%).
    // CPU is the binding resource here (6.65 of 8 cores while the device sits at
    // 60% of its measured frontier), so those cores are the constraint itself.
    //
    // Nearly all of those probes are MISSES: the memtables hold a few hundred
    // thousand recent keys out of a 20M keyspace. So the fix is not faster
    // locking, it is not taking the lock. A bit per key hash is set BEFORE the
    // insert and read with NO lock; a clear bit proves absence and the probe
    // returns immediately.
    //
    // CORRECTNESS. The bit is set before the entry is inserted and both complete
    // before Put returns, so any Get issued after a Put returns observes the bit
    // -- no false negative for a completed write. A Get racing an in-flight Put
    // may miss it, which is exactly what taking the shared lock a moment earlier
    // would also have done: there is no cross-operation snapshot guarantee to
    // break. Reset clears the bitmap while holding the lock exclusively, at which
    // point the table is empty, so clearing can never hide a live key. Stale set
    // bits are false POSITIVES: they cost one wasted locked probe, never an error.
    //
    // COST. bits = max_size/8, so a 4MB shard carries 64KB and a 32MB memtable-mb
    // config across 8 shards and ~4 live sets is ~2MB total. At ~43k entries per
    // shard that is ~8% fill, so ~92% of missing probes skip the lock entirely.
    // Deliberate: 2MB of RSS to buy back ~1 core on a CPU-bound workload.
    std::unique_ptr<std::atomic<uint64_t>[]> nf_bits_;
    size_t nf_words_ = 0;

    // ALLOCATES ONCE, EVER. Readers load nf_bits_ WITHOUT any lock, so
    // reallocating it on Reset would be a use-after-free on a live reader --
    // exactly the class of bug that costs missing keys. After construction this
    // only zeroes in place. A later Reset with a different max_size keeps the
    // original sizing, which shifts the false-positive rate slightly and nothing
    // else; a false positive is one wasted locked probe.
    //
    // Zeroing concurrently with a lock-free reader is benign: the reader may see
    // a cleared bit and report absence, which is correct, because Reset holds
    // rw_lock_ exclusively and the table is empty at that moment.
    void NfInit(size_t max_size) {
        // The filter is an opt-in diagnostic/workload knob. Do not reserve its
        // bitmap in the normal (disabled) configuration: at 8 x 48 MiB it was
        // 6 MiB per set, paid despite every lookup bypassing it.
        if (!NfEnabled()) {
            nf_bits_.reset();
            nf_words_ = 0;
            return;
        }
        if (nf_words_ == 0) {
            size_t bits = max_size / 8;
            if (bits < 4096) bits = 4096;
            const size_t words = (bits + 63) / 64;
            nf_bits_.reset(new std::atomic<uint64_t>[words]);
            nf_words_ = words;
        }
        for (size_t i = 0; i < nf_words_; ++i)
            nf_bits_[i].store(0, std::memory_order_relaxed);
    }
    void NfSet(uint64_t h) {
        // Default is DISABLED, so this used to burn an XXH3 hash and an atomic
        // fetch_or on every Put for a structure nothing reads.
        if (!nf_words_ || !NfEnabled()) return;
        const size_t bit = static_cast<size_t>(h % (nf_words_ * 64));
        nf_bits_[bit / 64].fetch_or(1ull << (bit % 64), std::memory_order_release);
    }
    // AXIOM_MT_NEGFILTER=0 disables the skip so both A/B arms are ONE binary and
    // no compile lands mid-measurement. Disabled still SETS bits (harmless) and
    // simply never claims absence, which is byte-for-byte the old behaviour.
    static bool NfEnabled() {
        static const bool on = [] {
            // DEFAULT OFF. The mechanism is proven (10x less lock traffic, 5.8x
            // less writer contention, 40M verified reads with zero false
            // negatives) but the A/B was net-neutral on device throughput: it
            // REALLOCATES capacity from writes to reads because this harness's
            // get-threads are unthrottled and absorb whatever is freed. Reads
            // +16% MiB/s and -26% latency, writes -28%, combined 494->467 MiB/s
            // (K 1.263->1.200), churn_wall 62.7->85.5s. Shipping that by default
            // would silently trade write drain rate for read latency.
            //
            // SUPERSEDED AND NOW MEASURED HARMFUL. That "steer the freed capacity"
            // hypothesis is dead: c1ba5eb made the Put fast path take
            // active_set_mutex_ SHARED, which removed the serialization that made
            // lock contention matter. With that in place, running this filter ON
            // TOP is strictly worse on every axis (20M/60M, full verify):
            //     churn      52.408s -> 59.006s   (-12.6%)
            //     ops/s    1,144,863 -> 1,016,845
            //     meanR       23,833 -> 24,290    (+1.9%, noise)
            //     meanLat      365us -> 514us     (+41%)
            //     combined  508 MiB/s -> 459      K 1.294 -> 1.171
            // The filter buys lock avoidance by SPENDING CPU: an extra XXH3 hash
            // plus an atomic on every Put and every probe, plus 2MB of bitmap in
            // cache. That paid when ~1.2 cores were burning in futex sleeps. It
            // does not pay now, because CPU is the binding resource and the lock
            // cost it removes is already gone. mt-sh at 87-136k/s (0.08-0.57%
            // contended) shows the filter working perfectly and still losing --
            // it optimises something that stopped mattering.
            //
            // Kept, not deleted: the mechanism and its instrumentation are the
            // evidence for that conclusion, and it would become relevant again if
            // memtable lock contention ever returns (e.g. many more reader threads
            // than shards, or a workload where Gets dominate).
            const char* e = std::getenv("AXIOM_MT_NEGFILTER");
            return e && e[0] == '1';
        }();
        return on;
    }
    bool NfMaybePresent(uint64_t h) const {
        if (!nf_words_ || !NfEnabled()) return true;   // never claim absence
        const size_t bit = static_cast<size_t>(h % (nf_words_ * 64));
        return (nf_bits_[bit / 64].load(std::memory_order_acquire) >>
                (bit % 64)) & 1ull;
    }
    static std::atomic<uint64_t>& NfSkip() { static std::atomic<uint64_t> v{0}; return v; }
public:
    static uint64_t NfSkipped() { return NfSkip().load(std::memory_order_relaxed); }
private:

    // LOCK CONTENTION COUNTERS (diagnostic). Writers are pinned to a sticky home
    // shard so they do not collide with each other, but a key can land in ANY
    // shard, so every Get must probe all of them -- shared locks against
    // exclusive inserts at ~1.2M/s. A perf profile put 18.4% of all CPU in locks
    // and wakeups (pthread_rwlock_unlock 5.86%, try_to_wake_up 4.09%), and CPU is
    // the binding resource at 6.65 of 8 cores, so the question of WHICH direction
    // contends is worth an exact answer rather than an inference.
    //
    // try_lock first: uncontended acquisition costs one extra atomic, and a
    // failure is definitionally contention. No timers, so this is cheap enough to
    // leave compiled in.
    // PER-THREAD, PADDED. These were plain shared atomics incremented on every
    // Put and every probe -- ~2.5-3.5M shared-cache-line RMWs/s purely for
    // diagnostics, i.e. the same cost class that c1ba5eb and dca9e80 existed to
    // remove. Instrumentation must not perturb what it measures. Each thread now
    // bumps its own cache line and the reader sums.
    struct alignas(64) CounterBlock {
        uint64_t ex_acq = 0, ex_contend = 0, sh_acq = 0, sh_contend = 0, ex_wait_ns = 0;
        char pad[64 - (5 * sizeof(uint64_t)) % 64];
    };
    static constexpr size_t kCounterSlots = 64;
    static CounterBlock* Counters() {
        static CounterBlock blocks[kCounterSlots];
        return blocks;
    }
    // Per-thread already, but still a load+add per Put and per probe; compiled out
    // with the rest of the instrumentation.
    static CounterBlock& MyCounters() {
        static std::atomic<size_t> next{0};
        static thread_local const size_t slot =
            next.fetch_add(1, std::memory_order_relaxed) % kCounterSlots;
        return Counters()[slot];
    }

public:
    struct LockStats { uint64_t ex_acq, ex_contend, sh_acq, sh_contend, ex_wait_ns; };
    static LockStats GetLockStats() {
        LockStats t{0, 0, 0, 0, 0};
        const CounterBlock* b = Counters();
        for (size_t i = 0; i < kCounterSlots; ++i) {
            t.ex_acq += b[i].ex_acq;       t.ex_contend += b[i].ex_contend;
            t.sh_acq += b[i].sh_acq;       t.sh_contend += b[i].sh_contend;
            t.ex_wait_ns += b[i].ex_wait_ns;
        }
        return t;
    }
private:
};

// Generation-boundary shard controller. A live MemtableSet never changes its
// geometry: its hash-to-shard mapping, per-shard resident limit and flush fan-in
// are fixed until it is sealed. The successor generation may use a different
// count while retaining the same aggregate byte budget.
class MemtableShardPolicy {
public:
    enum class Action { kHold, kGrow, kShrink };
    struct Decision {
        size_t shards;
        Action action;
    };

    explicit MemtableShardPolicy(size_t maximum_shards,
                                 bool adaptive = true)
        : maximum_shards_(std::max<size_t>(1, maximum_shards)),
          adaptive_(adaptive) {}

    Decision Next(size_t current_shards, size_t observed_writers);
    size_t MaximumShards() const { return maximum_shards_; }
    bool Adaptive() const { return adaptive_; }

private:
    static size_t RoundedWriterTarget(size_t writers, size_t maximum);

    size_t maximum_shards_;
    bool adaptive_;
    size_t shrink_candidate_ = 0;
    unsigned shrink_streak_ = 0;
};

// Manages one immutable generation of memtable shards.
// Lifecycle: Creation → Loading (data insertion) → Locking → Flushing → Destruction
// The database manages active MemtableSet and queue of flushing ones
class MemtableSet {
    friend struct DatabaseSnapshotTestPeer;
public:
    // Initialize with num_memtables memtables, each with max_size limit
    MemtableSet(size_t num_memtables, size_t max_size = 64 * 1024 * 1024,
                size_t expected_entry_bytes = 32,
                size_t max_resident_bytes = 0,
                MemtableBudgetController::Reservation reservation = {},
                size_t flush_workspace_bytes = 0,
                std::shared_ptr<MemtableRecyclers> recyclers = {});

    ~MemtableSet();

    // Select an available memtable using an on-demand writer lease. A writer
    // keeps one shard until it is full, then atomically claims an unowned shard.
    // This keeps the shard lock cache-local even when a generation has more
    // shards than writers. Once every remaining shard already has an owner,
    // unavoidable tail sharing is sticky rather than round-robin.
    // Returns nullptr if all memtables are full or if the set is locked.
    Memtable* SelectMemtable(size_t writer_slot);

    // ─── KEY-DETERMINISTIC SHARD SELECTION (AXIOM_MT_KEYSHARD=1, default off) ──
    //
    // WHY. SelectMemtable() picks by WRITER THREAD (sticky home shard, for rwlock
    // cache locality). Two consequences, both bad for reads:
    //   1. a key can occupy SEVERAL shards of one set, so Get must scan them all
    //      and resolve by sequence number -- ~35 probes/Get measured (mt-sh
    //      1,659,027/s against r/s 46,982), and `mem` is 8.5us of a Get's ~23us of
    //      CPU, its single largest reducible component;
    //   2. that duplicate is what made the stale-read bug possible in the first
    //      place (Get used to resolve by shard INDEX -- 64/64 stale, see
    //      --test-memtable-order).
    // Routing by KEY puts each key in exactly one shard per set: the scan drops to
    // one probe, and the duplicate becomes impossible by construction rather than
    // repaired after the fact.
    //
    // THE INVARIANT: if the key's shard is full, return nullptr so the caller SEALS
    // THE SET. NEVER fall back to another shard -- a fallback recreates the
    // multi-shard duplicate and breaks single-shard reads. The Put slow path
    // already treats nullptr as "rotate", so this needs no new machinery. Cost is
    // sealing at ~99.5% of capacity instead of 100% (with ~300k entries per shard
    // the fullest shard leads the mean by ~0.5%), which is negligible.
    //
    // THE BIT SPLIT IS NOT ARBITRARY. Memtable slots are indexed by (h &
    // slot_mask_) -- LOW bits. Choosing the shard with (h % num_memtables_) would
    // also use low bits, making every key in a shard congruent mod num_memtables_
    // so their slots collide into 1/num_memtables_ of the table. Measured on 2M
    // keys: (h % 8) used 1 of 8 slot-residue classes; ((h >> 32) % 8) used 8 of 8
    // with 0.307% shard skew.
    static bool KeyShardEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("AXIOM_MT_KEYSHARD");
            return e && e[0] == '1';
        }();
        return on;
    }
    size_t ShardForHash(uint64_t h) const {
        return static_cast<size_t>((h >> 32) % num_memtables_);
    }
    // Returns the key's shard, or nullptr if that shard is full / the set is locked.
    Memtable* SelectMemtableForKey(uint64_t h, size_t writer_slot) {
        if (is_locked_.load(std::memory_order_acquire)) return nullptr;
        ObserveWriter(writer_slot);
        Memtable* m = memtables_[ShardForHash(h)];
        return m->IsFull() ? nullptr : m;
    }
    Memtable* MemtableForHash(uint64_t h) const { return memtables_[ShardForHash(h)]; }
    // Set-level merged order view for an IMMUTABLE (locked, writer-drained)
    // set: every shard's index merged into one array sorted by (key asc,
    // sequence desc), so a scan opens one cursor per set instead of one per
    // shard run (32 shards x several runs before). Reader-built once under a
    // try_lock; ~16 B per record of the set, bounded by the memtable budget.
    // Returns nullptr while the set is still writable or another reader is
    // building; callers then fall back to per-shard cursors.
    struct __attribute__((packed)) MergedEntry {
        uint64_t prefix;
        Memtable::SlotId id;
        uint16_t shard;
        uint16_t pad = 0;
    };
    struct MergedOrderIndex {
        std::vector<MergedEntry> entries;
        std::vector<std::shared_ptr<const Memtable::OrderIndexState>> keep;
    };
    std::shared_ptr<const MergedOrderIndex> MergedOrder(bool allow_build = true);
    // A scan is about to search every shard's ordered view (Memtable MERGES).
    void CountScanSearch() { scan_searches_.fetch_add(1, std::memory_order_relaxed); }

    // Check if all memtables are full
    bool AreAllFull() const;

    // Geometry is immutable for the set's lifetime. Returning the owned vector
    // avoids allocating and copying one pointer array on every Get probe.
    const std::vector<Memtable*>& GetMemtables() const { return memtables_; }
    Memtable::MemoryUsage GetMemoryUsage() const;

    // Lock the set to prevent new writes (call before moving to flush queue)
    void Lock();

    // Check if set is locked
    bool IsLocked() const;
    // A batch publication (and its sealed predecessor) is a complete flush
    // boundary even when the optional coalescer has no next partner.
    void RequestImmediateFlush() noexcept { immediate_flush_ = true; }
    bool RequiresImmediateFlush() const noexcept { return immediate_flush_; }
    // Roll back a failed private-batch handoff. The database still owns this
    // empty active set and holds its rotation mutex; admitted writers drained.
    void ReopenEmptyAfterFailedPublication() noexcept {
        if (GetSequenceRange()) std::terminate();
        is_locked_.store(false, std::memory_order_release);
    }
    // Caller retains active-set ownership and its rotation mutex. No queue
    // handoff occurred, so admitted writers and new selections may continue.
    void ReopenAfterFailedSeal() noexcept {
        is_locked_.store(false, std::memory_order_release);
    }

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
    size_t ObservedWriterCount() const {
        return static_cast<size_t>(__builtin_popcountll(
            observed_writer_mask_.load(std::memory_order_relaxed)));
    }
    size_t LeasedShardCount() const {
        return leased_shards_.load(std::memory_order_relaxed);
    }
    size_t LeaseMissCount() const {
        return lease_misses_.load(std::memory_order_relaxed);
    }
    size_t ResidentBudgetBytes() const { return resident_reservation_.bytes(); }
    size_t FlushWorkspaceBytes() const { return flush_workspace_bytes_; }

    // Logical placement is assigned when the set is created. Flush workers may
    // finish out of order, so neither bucket ID nor flush completion order is a
    // valid generation clock.
    void AssignL0Position(uint64_t generation_seq, uint32_t slot) {
        l0_generation_seq_ = generation_seq;
        l0_generation_slot_ = slot;
    }
    uint64_t L0GenerationSeq() const { return l0_generation_seq_; }
    uint32_t L0GenerationSlot() const { return l0_generation_slot_; }
    // Idle L0 close (Database::TryCloseL0GenerationIdle): the sealed set's
    // flush covers this many logical slots so the open generation completes
    // without waiting for arrivals that may never come. 0 = ordinary (one).
    void SetL0SpanOverride(uint32_t span) { l0_span_override_ = span; }
    uint32_t L0SpanOverride() const { return l0_span_override_; }
    std::optional<std::pair<uint64_t, uint64_t>> GetSequenceRange() const;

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
    bool HasReaders() const { return readers_.load(std::memory_order_acquire) != 0; }
    // Called by the owner immediately before destruction, AFTER the set has been
    // unregistered from every collection a Get could find it through.
    void WaitForReaders() const {
        while (readers_.load(std::memory_order_acquire) != 0) {
            std::this_thread::yield();
        }
    }
    // Process-wide count of destroyed sets, advanced before a set's storage is
    // released. A suspended iterator holds no reader credit; after it
    // re-registers, an unchanged count proves that no set it remembers was
    // destroyed and that no remembered address now names a newer set.
    static uint64_t Retirements() {
        return RetirementCounter().load(std::memory_order_acquire);
    }

private:
    static std::atomic<uint64_t>& RetirementCounter() {
        static std::atomic<uint64_t> v{0};
        return v;
    }
    void ObserveWriter(size_t writer_slot) {
        // One RMW per writer per generation, never one per Put. The epoch is
        // process-unique, so allocator address reuse cannot suppress a new
        // generation's observation.
        static thread_local uint64_t observed_epoch = 0;
        if (observed_epoch == lease_epoch_) return;
        observed_writer_mask_.fetch_or(
            uint64_t{1} << (writer_slot % 64), std::memory_order_relaxed);
        observed_epoch = lease_epoch_;
    }

    // Declared first so it is destroyed last. The hard-budget reservation must
    // remain charged until every shard below has released generation-owned
    // arena, record and lookup memory.
    MemtableBudgetController::Reservation resident_reservation_;
    std::shared_ptr<MemtableRecyclers> recyclers_;
    // A slice of that SAME reservation, unavailable to shard allocations.
    // The flush borrows it; it cannot outlive source publication/reader drain.
    const size_t flush_workspace_bytes_;
    // Destroyed after the shards, before releasing their resident reservation.
    // Bytes are charged exactly once through each shard's disjoint slot view.
    MmapLargeVector<std::atomic<Memtable::SlotId>> set_slots_;
    std::vector<Memtable*> memtables_;
    std::unique_ptr<std::atomic<uint64_t>[]> shard_owners_;
    const uint64_t lease_epoch_;
    std::atomic<uint64_t> observed_writer_mask_{0};
    std::atomic<size_t> leased_shards_{0};
    std::atomic<size_t> lease_misses_{0};
    std::shared_ptr<const MergedOrderIndex> merged_order_;
    std::mutex merged_build_mutex_;
    std::atomic<uint64_t> scan_searches_{0};   // scans that searched every shard's view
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
    uint64_t l0_generation_seq_ = 0;
    uint32_t l0_generation_slot_ = 0;
    uint32_t l0_span_override_ = 0;
    bool immediate_flush_ = false;
    mutable std::atomic<int> readers_{0};
};

} // namespace axiom

#endif // MEMTABLE_H
