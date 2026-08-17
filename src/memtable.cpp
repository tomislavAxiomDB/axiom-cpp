#include "memtable.h"
#include <chrono>
#include "varint.h"
#include <algorithm>
#include <cstring>

namespace axiom {

namespace {
size_t SlotCapacity(size_t max_size, size_t expected_entry_bytes) {
    expected_entry_bytes = std::max<size_t>(1, expected_entry_bytes);
    size_t want = static_cast<size_t>(
        (max_size / expected_entry_bytes) / 0.7) + 1;
    size_t cap = 1024;
    while (cap < want) cap <<= 1;
    return cap;
}
size_t RecordCapacity(size_t max_size, size_t slot_capacity) {
    // One record per live slot plus bounded update versions. The record limit
    // independently prevents zero-length/same-key update churn from growing
    // record blocks forever while arena usage remains flat.
    return std::max(slot_capacity,
                    max_size / sizeof(MemtableSlot)) + 64;
}
}

Memtable::Memtable(size_t max_size, size_t expected_entry_bytes)
    : max_memtable_size_(max_size) {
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
    const size_t cap = SlotCapacity(max_size, expected_entry_bytes);
    slots_ = std::vector<std::atomic<SlotId>>(cap);
    for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
    slot_mask_ = cap - 1;
    entries_ = 0;
    max_record_count_ = RecordCapacity(max_size, cap);
    rec_block_capacity_ = (max_record_count_ + kRecordAdmissionSlack +
                           kRecordsPerBlock - 1) / kRecordsPerBlock;
    rec_block_index_.reset(new std::atomic<MemSlot*>[rec_block_capacity_]);
    for (size_t i = 0; i < rec_block_capacity_; ++i)
        rec_block_index_[i].store(nullptr, std::memory_order_relaxed);
    NfInit(max_size);
}

Memtable::~Memtable() {
}

void Memtable::Reset(size_t max_size, size_t expected_entry_bytes) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    // Clearing slots is O(capacity) but capacity is a config constant, and it
    // must happen before the arena is released: a stale slot would point at
    // freed slab memory and a lock-free reader has no way to know.
    for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
    const size_t required_slots = SlotCapacity(max_size, expected_entry_bytes);
    // The recycler is process-global, so a later Database may use a different
    // hint. Resize in either direction while the object is dead; otherwise an
    // old conservative table silently defeats right-sizing for that instance.
    if (required_slots != slots_.size()) {
        slots_ = std::vector<std::atomic<SlotId>>(required_slots);
        for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
        slot_mask_ = required_slots - 1;
    }
    entries_ = 0;
    rec_blocks_.clear();
    rec_count_ = 0;
    max_record_count_ = RecordCapacity(max_size, required_slots);
    const size_t required_blocks = (max_record_count_ + kRecordAdmissionSlack +
                                    kRecordsPerBlock - 1) / kRecordsPerBlock;
    if (required_blocks != rec_block_capacity_) {
        rec_block_capacity_ = required_blocks;
        rec_block_index_.reset(new std::atomic<MemSlot*>[rec_block_capacity_]);
    }
    for (size_t i = 0; i < rec_block_capacity_; ++i)
        rec_block_index_[i].store(nullptr, std::memory_order_relaxed);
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
        const SlotId cur_id = slots_[i].load(std::memory_order_relaxed);
        if (cur_id == 0) {
            // New entry: key and value both copied into the arena, then one
            // release-store publishes a fully-formed immutable record.
            auto [ns, ns_id] = NewRecord();
            ns->key = arena_.Copy(key, key_len);
            ns->key_len = static_cast<uint32_t>(key_len);
            ns->value = arena_.Copy(value, value_len);
            ns->value_len = static_cast<uint32_t>(value_len);
            ns->sequence_number = sequence_number;
            ns->hash = h;
            slots_[i].store(ns_id, std::memory_order_release);
            ++entries_;
            total_on_disk_size_ += new_entry_size;
            return;
        }
        const MemSlot* cur = RecordForId(cur_id);
        if (cur->hash == h && cur->key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            // Update: a FRESH record replaces the slot. The superseded one stays
            // dead in the arena until Reset (bulk-freed), which is exactly the
            // pre-existing "updates replace" accounting; a reader holding the old
            // pointer sees the previous value, never a torn one.
            const size_t old_entry_size =
                VarintSize(cur->key_len) + cur->key_len +
                VarintSize(cur->value_len) + cur->value_len;
            auto [ns, ns_id] = NewRecord();
            ns->key = cur->key;                 // key bytes already in the arena
            ns->key_len = cur->key_len;
            ns->value = arena_.Copy(value, value_len);
            ns->value_len = static_cast<uint32_t>(value_len);
            ns->sequence_number = sequence_number;
            ns->hash = h;
            slots_[i].store(ns_id, std::memory_order_release);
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
        const SlotId cur_id = slots_[i].load(std::memory_order_acquire);
        if (cur_id == 0) return false;
        const MemSlot* cur = RecordForId(cur_id);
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
        const SlotId cur_id = slots_[i].load(std::memory_order_acquire);
        if (cur_id == 0) return false;
        const MemSlot* cur = RecordForId(cur_id);
        if (cur->hash == h && cur->key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            // Read the sequence BEFORE the value, and re-read the slot after, so a
            // concurrent in-place replacement cannot pair one record's seq with
            // another's bytes. Records are immutable once published, so a stable
            // pointer across the copy means the pair is self-consistent.
            const uint64_t seq = cur->sequence_number;
            value_out.assign(cur->value, cur->value + cur->value_len);
            if (slots_[i].load(std::memory_order_acquire) == cur_id) {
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
            const SlotId id = sl.load(std::memory_order_acquire);
            if (id == 0) continue;
            const MemSlot* p = RecordForId(id);
            records.push_back(MemtableRecord{p});
        }
    }
    // MemtableRecord is one pointer, so sort it directly. The previous index
    // and gather buffers were retained per flush thread and dominated RSS.
    const size_t nrec = records.size();
    if (nrec < 2) return records;
    std::sort(records.begin(), records.end(),
              [](const MemtableRecord& a, const MemtableRecord& b) {
                  return MemSpanLess(a.key(), b.key());
              });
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

Memtable::MemoryUsage Memtable::GetMemoryUsage() const {
    std::shared_lock<std::shared_mutex> lock(rw_lock_);
    MemoryUsage m;
    m.arena_used = arena_.Used();
    m.arena_allocated = arena_.AllocatedBytes();
    m.slot_array = slots_.capacity() * sizeof(slots_[0]);
    m.record_blocks = rec_blocks_.size() * kRecordsPerBlock * sizeof(MemSlot);
    m.negative_filter = nf_words_ * sizeof(std::atomic<uint64_t>);
    m.entries = entries_;
    return m;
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
    if (rec_count_ >= max_record_count_) return true;
    return footprint >= max_memtable_size_;
}

// MemtableSet implementation

MemtableSet::MemtableSet(size_t num_memtables, size_t max_size,
                         size_t expected_entry_bytes)
    : round_robin_counter_(0),
      is_locked_(false),
      num_memtables_(num_memtables) {

    memtables_.reserve(num_memtables);
    for (size_t i = 0; i < num_memtables; ++i) {
        Memtable* m = MemtablePool::Instance().Get();
        if (m != nullptr) {
            m->Reset(max_size, expected_entry_bytes);  // clear contents, keep slot capacity
        } else {
            m = new Memtable(max_size, expected_entry_bytes);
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

Memtable::MemoryUsage MemtableSet::GetMemoryUsage() const {
    Memtable::MemoryUsage total;
    for (const Memtable* m : memtables_) total += m->GetMemoryUsage();
    return total;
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
