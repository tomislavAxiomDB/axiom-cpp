#include "memtable.h"
#include <chrono>
#include "varint.h"
#include <algorithm>
#include <cstring>

namespace axiom {

Memtable::Memtable(size_t max_size) : max_memtable_size_(max_size) {
    // Slot array sized from the shard's BYTE budget, so it never grows and no
    // reader can ever have an entry moved under it. The shard budget is
    // AdaptiveSetBytes()/num_memtables (~4 MiB at --memtable-mb 32 with 8
    // shards), and 32 B is a conservative floor for an on-disk entry, so
    // budget/32 bounds the entries the byte limit can admit. Capacity is that
    // over the max load factor, rounded up to a power of two for masking.
    // Cost: ~2 MiB of slot array per 4 MiB shard, comparable to the absl table
    // it replaces (~36 B/slot there vs 8 B here plus a 40 B arena record).
    // IsFull() also trips on slot occupancy, so exceeding capacity is
    // impossible rather than merely unlikely; an early rotation is harmless.
    size_t want = static_cast<size_t>((max_size / 32) / kMaxLoad) + 1;
    size_t cap = 1024;
    while (cap < want) cap <<= 1;
    slots_ = std::vector<std::atomic<const MemSlot*>>(cap);
    for (auto& sl : slots_) sl.store(nullptr, std::memory_order_relaxed);
    slot_mask_ = cap - 1;
    entries_ = 0;
    NfInit(max_size);
}

Memtable::~Memtable() {
}

void Memtable::Reset(size_t max_size) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    // Clearing slots is O(capacity) but capacity is a config constant, and it
    // must happen before the arena is released: a stale slot would point at
    // freed slab memory and a lock-free reader has no way to know.
    for (auto& sl : slots_) sl.store(nullptr, std::memory_order_relaxed);
    entries_ = 0;
    rec_blocks_.clear();
    rec_used_ = kRecordsPerBlock;
    arena_.ReleaseSlabs();
    total_on_disk_size_ = 0;
    max_memtable_size_ = max_size;
    min_sequence_.store(UINT64_MAX, std::memory_order_relaxed);
    max_sequence_.store(0, std::memory_order_relaxed);
    NfInit(max_size);   // safe: holding rw_lock_ exclusively and the table is empty
}

void Memtable::Put(const uint8_t* key, size_t key_len,
                   const uint8_t* value, size_t value_len,
                   uint64_t sequence_number) {
    uint64_t old_min = min_sequence_.load(std::memory_order_relaxed);
    while (sequence_number < old_min &&
           !min_sequence_.compare_exchange_weak(old_min, sequence_number,
                                                std::memory_order_relaxed)) {}
    uint64_t old_max = max_sequence_.load(std::memory_order_relaxed);
    while (sequence_number > old_max &&
           !max_sequence_.compare_exchange_weak(old_max, sequence_number,
                                                std::memory_order_relaxed)) {}
    const MemSpan probe{key, static_cast<uint32_t>(key_len)};
    const size_t key_varint_size = VarintSize(static_cast<uint32_t>(key_len));
    const size_t value_varint_size = VarintSize(static_cast<uint32_t>(value_len));
    const size_t new_entry_size = key_varint_size + key_len + value_varint_size + value_len;

    // Set before inserting: a Get issued after this Put returns must see the bit.
    // NfSet itself checks NfEnabled(), but the HASH is computed here, so guard it
    // too or the disabled path still pays for it on every Put.
    if (NfEnabled()) NfSet(MemSpanHash{}(probe));

#if AXIOM_INSTRUMENT
    CounterBlock& ctr = MyCounters();
    ++ctr.ex_acq;
#endif
    std::unique_lock<std::shared_mutex> lock(rw_lock_, std::try_to_lock);
    if (!lock.owns_lock()) {
        // Contention COUNT was measured; the TIME was not. With the global set
        // mutex no longer serialising Puts, this is one of the two remaining
        // places a writer can block.
#if AXIOM_INSTRUMENT
        ++ctr.ex_contend;
        const auto t0 = std::chrono::steady_clock::now();
        lock.lock();
        ctr.ex_wait_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0).count());
#else
        lock.lock();
#endif
    }

    // Linear probe. Writers hold rw_lock_ exclusively so they never race each
    // other here; only the PUBLICATION has to be atomic, because readers walk
    // this array with no lock at all.
    const uint64_t h = MemSpanHash{}(probe);
    size_t i = h & slot_mask_;
    for (;;) {
        const MemSlot* cur = slots_[i].load(std::memory_order_relaxed);
        if (cur == nullptr) {
            // New entry: key and value both copied into the arena, then one
            // release-store publishes a fully-formed immutable record.
            MemSlot* ns = NewRecord();
            ns->key = arena_.Copy(key, key_len);
            ns->key_len = static_cast<uint32_t>(key_len);
            ns->value = arena_.Copy(value, value_len);
            ns->value_len = static_cast<uint32_t>(value_len);
            ns->sequence_number = sequence_number;
            ns->hash = h;
            slots_[i].store(ns, std::memory_order_release);
            ++entries_;
            total_on_disk_size_ += new_entry_size;
            return;
        }
        if (cur->hash == h && cur->key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            // Update: a FRESH record replaces the slot. The superseded one stays
            // dead in the arena until Reset (bulk-freed), which is exactly the
            // pre-existing "updates replace" accounting; a reader holding the old
            // pointer sees the previous value, never a torn one.
            const size_t old_entry_size =
                VarintSize(cur->key_len) + cur->key_len +
                VarintSize(cur->value_len) + cur->value_len;
            MemSlot* ns = NewRecord();
            ns->key = cur->key;                 // key bytes already in the arena
            ns->key_len = cur->key_len;
            ns->value = arena_.Copy(value, value_len);
            ns->value_len = static_cast<uint32_t>(value_len);
            ns->sequence_number = sequence_number;
            ns->hash = h;
            slots_[i].store(ns, std::memory_order_release);
            total_on_disk_size_ = total_on_disk_size_ - old_entry_size + new_entry_size;
            return;
        }
        i = (i + 1) & slot_mask_;
    }
}

bool Memtable::Get(const uint8_t* key, size_t key_len,
                   std::vector<uint8_t>& value_out) const {
    const MemSpan probe{key, static_cast<uint32_t>(key_len)};

    // A clear bit PROVES this shard never held the key: skip the lock entirely.
    // This is the whole point -- ~30 shards are probed per Get and nearly all
    // miss, so the lock traffic they generated was pure overhead.
    if (!NfMaybePresent(MemSpanHash{}(probe))) {
        NfSkip().fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    // NO LOCK. The slot array never grows (pre-sized from the byte budget) and
    // records are immutable once published by a single release-store, so an
    // acquire-load yields either the previous record or the complete new one.
    // This is the point of the whole change: the ~30-shard probe fanout was
    // 79-85% of the Get prefix and ~27us of its 43us was blocking on this lock
    // (1dc2716). Writers still hold rw_lock_ exclusively against each other, so
    // the write path is untouched.
#if AXIOM_INSTRUMENT
    CounterBlock& ctr = MyCounters();
    ++ctr.sh_acq;                       // now counts PROBES, not lock acquisitions
#endif
    const uint64_t h = MemSpanHash{}(probe);
    size_t i = h & slot_mask_;
    for (;;) {
        // A null slot terminates the chain: there are no deletions, so nothing
        // can have been erased from the middle of a probe sequence.
        const MemSlot* cur = slots_[i].load(std::memory_order_acquire);
        if (cur == nullptr) return false;
        if (cur->hash == h && cur->key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            value_out.assign(cur->value, cur->value + cur->value_len);
            return true;
        }
        i = (i + 1) & slot_mask_;
    }
}

// Identical probe to Get(), additionally reporting the record's sequence number.
// See the header comment on GetWithSeq for why the caller needs it: one key can
// occupy several memtables of the same set (sticky per-WRITER-THREAD shard, not
// per key), and only the sequence number distinguishes newer from older.
bool Memtable::GetWithSeq(const uint8_t* key, size_t key_len,
                          std::vector<uint8_t>& value_out,
                          uint64_t& seq_out) const {
    const MemSpan probe{key, static_cast<uint32_t>(key_len)};
    if (!NfMaybePresent(MemSpanHash{}(probe))) {
        NfSkip().fetch_add(1, std::memory_order_relaxed);
        return false;
    }
#if AXIOM_INSTRUMENT
    CounterBlock& ctr = MyCounters();
    ++ctr.sh_acq;
#endif
    const uint64_t h = MemSpanHash{}(probe);
    size_t i = h & slot_mask_;
    for (;;) {
        const MemSlot* cur = slots_[i].load(std::memory_order_acquire);
        if (cur == nullptr) return false;
        if (cur->hash == h && cur->key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            // Read the sequence BEFORE the value, and re-read the slot after, so a
            // concurrent in-place replacement cannot pair one record's seq with
            // another's bytes. Records are immutable once published, so a stable
            // pointer across the copy means the pair is self-consistent.
            const uint64_t seq = cur->sequence_number;
            value_out.assign(cur->value, cur->value + cur->value_len);
            if (slots_[i].load(std::memory_order_acquire) == cur) {
                seq_out = seq;
                return true;
            }
            // Slot was replaced mid-copy: retry this index, which now holds the
            // newer record (probe chains never move an existing key).
            continue;
        }
        i = (i + 1) & slot_mask_;
    }
}

std::vector<MemtableRecord> Memtable::SnapshotSorted() const {
    std::vector<MemtableRecord> records;
    {
        // Shared lock still taken: this runs on rotated (sealed) sets, and it
        // excludes a concurrent Reset recycling the arena underneath us.
        std::shared_lock<std::shared_mutex> lock(rw_lock_);
        records.reserve(entries_);
        for (const auto& sl : slots_) {
            const MemSlot* p = sl.load(std::memory_order_acquire);
            if (p == nullptr) continue;
            MemtableRecord r;
            r.key = MemSpan{p->key, p->key_len};
            r.value = MemSpan{p->value, p->value_len};
            r.sequence_number = p->sequence_number;
            records.push_back(r);
        }
    }
    // Sort indices, not the 40-byte MemtableRecords: the comparison sort does
    // O(n log n) swaps, and swapping 4-byte indices instead of full records
    // cuts the sort's memory traffic ~10x (a single gather pass reorders the
    // records at the end). SnapshotSorted was ~2.4% of load CPU at flush time.
    const size_t nrec = records.size();
    if (nrec < 2) return records;
    // The index array is reused per-thread: at flush scale this is multiple MB,
    // so allocating it per call went through mmap/munmap (syscall pair plus TLB
    // shootdowns) and contended glibc's arena locks — and SnapshotSorted is
    // called once per memtable per flush, across 20 flush threads. The buffer is
    // CONSTANT in size (bounded by entries per memtable, a config constant), so
    // it does not scale with the dataset.
    static thread_local std::vector<uint32_t> idx_tls;
    idx_tls.resize(nrec);
    std::vector<uint32_t>& idx = idx_tls;
    for (size_t i = 0; i < nrec; ++i) idx[i] = static_cast<uint32_t>(i);
    std::sort(idx.begin(), idx.end(),
              [&records](uint32_t a, uint32_t b) {
                  return MemSpanLess(records[a].key, records[b].key);
              });
    // Gather into a REUSED thread_local buffer, then swap it into `records` so
    // the sorted data is what we return and the old buffer is retained as next
    // call's scratch. Both buffers keep their capacity, so the steady state
    // allocates only `records` itself (which must be allocated — it is returned
    // by value); the previous code allocated a second records-sized vector on
    // every call, multi-MB at flush scale.
    //
    // NOT an in-place cycle permutation: idx[i] is the ORIGINAL index of the
    // element belonging at sorted position i, and the textbook
    // swap(a[i],a[idx[i]]) / swap(idx[i],idx[idx[i]]) loop applies the INVERSE
    // of that mapping. I shipped that briefly and it wrote SSTables with keys
    // out of order — the 20M at-rest sweep reported 2.1M missing keys. Verified
    // with a 3-element case: idx={1,2,0} on "ABC" must give "BCA"; the in-place
    // loop gives "CAB" (scratchpad/permtest.cpp). A gather cannot get this
    // wrong: dst[i] = src[idx[i]] is the definition.
    static thread_local std::vector<MemtableRecord> sorted_tls;
    sorted_tls.resize(nrec);
    for (size_t i = 0; i < nrec; ++i) sorted_tls[i] = records[idx[i]];
    records.swap(sorted_tls);
    return records;
}

size_t Memtable::GetSize() const {
    return total_on_disk_size_;
}

size_t Memtable::GetMaxSize() const {
    return max_memtable_size_;
}

size_t Memtable::GetEntryCount() const {
    std::shared_lock<std::shared_mutex> lock(rw_lock_);
    return entries_;
}

std::optional<std::pair<uint64_t, uint64_t>> Memtable::GetSequenceRange() const {
    const uint64_t lo = min_sequence_.load(std::memory_order_relaxed);
    if (lo == UINT64_MAX) return std::nullopt;
    return std::make_pair(lo, max_sequence_.load(std::memory_order_relaxed));
}

bool Memtable::IsFull() const {
    // Fullness is the larger of the on-disk estimate and actual arena usage:
    // under same-key update churn the arena accumulates dead value versions
    // that the on-disk estimate (which replaces sizes) does not see, and the
    // memtable's real memory footprint must stay bounded regardless.
    const size_t footprint =
        total_on_disk_size_ > arena_.Used() ? total_on_disk_size_ : arena_.Used();
    // Slot occupancy is a hard second bound: linear probing degrades as load
    // approaches 1 and the array cannot grow, so rotate before that. Rotating a
    // little early only makes a slightly smaller flush.
    if (entries_ >= static_cast<size_t>(slots_.size() * kMaxLoad)) return true;
    return footprint >= max_memtable_size_;
}

// MemtableSet implementation

MemtableSet::MemtableSet(size_t num_memtables, size_t max_size)
    : round_robin_counter_(0),
      is_locked_(false),
      num_memtables_(num_memtables) {

    memtables_.reserve(num_memtables);
    for (size_t i = 0; i < num_memtables; ++i) {
        Memtable* m = MemtablePool::Instance().Get();
        if (m != nullptr) {
            m->Reset(max_size);  // clear contents, keep map capacity
        } else {
            m = new Memtable(max_size);
        }
        memtables_.push_back(m);
    }
}

MemtableSet::~MemtableSet() {
    // Recycle memtables (map capacity survives — see MemtablePool); over-cap
    // ones are deleted. Sets die only after their run's metadata publishes,
    // so there are no concurrent users here.
    for (Memtable* memtable : memtables_) {
        if (!MemtablePool::Instance().Put(memtable)) {
            delete memtable;
        }
    }
    memtables_.clear();
}

Memtable* MemtableSet::SelectMemtable() {
    // Return nullptr immediately if set is locked
    if (is_locked_.load(std::memory_order_acquire)) {
        return nullptr;
    }

    // Sticky per-thread shard: each writer thread pins to one home shard so
    // that shard's rwlock cache line stays core-local instead of bouncing
    // between every core (global round-robin marched all writers through all
    // locks — coherence traffic measured at ~50% of cycles as pure
    // pthread_rwlock_wrlock time with near-zero actual queueing). Load stays
    // balanced because every writer inserts equal volume; a full home shard
    // falls through to the shared round-robin walk below.
    static std::atomic<size_t> next_home{0};
    thread_local size_t home = next_home.fetch_add(1, std::memory_order_relaxed);
    {
        Memtable* mine = memtables_[home % num_memtables_];
        if (!mine->IsFull()) return mine;
    }

    size_t start_idx = round_robin_counter_.fetch_add(1, std::memory_order_relaxed) % num_memtables_;
    size_t idx = start_idx;

    // Try all memtables starting from round-robin position
    do {
        Memtable* memtable = memtables_[idx];

        // Skip if full
        if (!memtable->IsFull()) {
            return memtable;
        }

        idx = (idx + 1) % num_memtables_;
    } while (idx != start_idx);

    // All memtables are full
    return nullptr;
}

std::optional<std::pair<uint64_t, uint64_t>> MemtableSet::GetSequenceRange() const {
    uint64_t lo = UINT64_MAX;
    uint64_t hi = 0;
    for (const Memtable* memtable : memtables_) {
        const auto range = memtable->GetSequenceRange();
        if (!range) continue;
        lo = std::min(lo, range->first);
        hi = std::max(hi, range->second);
    }
    if (lo == UINT64_MAX) return std::nullopt;
    return std::make_pair(lo, hi);
}

bool MemtableSet::AreAllFull() const {
    for (const auto& memtable : memtables_) {
        if (!memtable->IsFull()) {
            return false;
        }
    }
    return true;
}

std::vector<Memtable*> MemtableSet::GetMemtables() const {
    std::vector<Memtable*> result;
    result.reserve(num_memtables_);
    for (Memtable* memtable : memtables_) {
        result.push_back(memtable);
    }
    return result;
}

void MemtableSet::Lock() {
    is_locked_.store(true, std::memory_order_release);
}

bool MemtableSet::IsLocked() const {
    return is_locked_.load(std::memory_order_acquire);
}

size_t MemtableSet::GetCount() const {
    return num_memtables_;
}

} // namespace axiom
