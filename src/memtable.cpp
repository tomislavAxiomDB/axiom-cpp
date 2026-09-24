#include "memtable.h"
#include <chrono>
#include "varint.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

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
size_t StoredPayloadBytes(size_t bytes) {
    if (bytes > UINT32_MAX) return std::numeric_limits<size_t>::max();
    if (bytes < MemtableSlot::kExtendedLength) return bytes;
    if (bytes > std::numeric_limits<size_t>::max() - 4)
        return std::numeric_limits<size_t>::max();
    return bytes + 4;
}
uint64_t NextMemtableSetEpoch() {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
}

size_t MemtableShardPolicy::RoundedWriterTarget(size_t writers,
                                                size_t maximum) {
    writers = std::max<size_t>(1, std::min(writers, maximum));
    size_t target = 1;
    while (target < writers && target <= maximum / 2) target <<= 1;
    if (target < writers) target = maximum;
    return std::min(target, maximum);
}

MemtableShardPolicy::Decision MemtableShardPolicy::Next(
    size_t current_shards, size_t observed_writers) {
    current_shards = std::max<size_t>(1, current_shards);
    if (!adaptive_) return {current_shards, Action::kHold};

    const size_t target = RoundedWriterTarget(observed_writers,
                                               maximum_shards_);

    // Writer growth is actionable after one complete generation. Lease misses
    // are deliberately not an independent growth signal: once every shard has
    // an owner, an uneven generation tail can make a fast writer share a slow
    // writer's final shard even when shards == writers. The writer census is
    // the stable capacity signal; misses remain a diagnostic for the lease
    // mechanism itself.
    if (target > current_shards) {
        shrink_candidate_ = 0;
        shrink_streak_ = 0;
        return {target, Action::kGrow};
    }
    if (target == current_shards) {
        shrink_candidate_ = 0;
        shrink_streak_ = 0;
        return {current_shards, Action::kHold};
    }

    // Shrink only after two consecutive completed generations support it.
    // If demand falls further during the second generation, shrink to the
    // first generation's conservative candidate; a still-lower count must be
    // confirmed separately.
    if (shrink_candidate_ == 0 || target > shrink_candidate_) {
        shrink_candidate_ = target;
        shrink_streak_ = 1;
        return {current_shards, Action::kHold};
    }
    if (++shrink_streak_ < 2)
        return {current_shards, Action::kHold};

    const size_t next = shrink_candidate_;
    shrink_candidate_ = 0;
    shrink_streak_ = 0;
    return {next, Action::kShrink};
}

Memtable::Memtable(size_t max_size, size_t expected_entry_bytes,
                   size_t max_resident_bytes)
    : Memtable(max_size, expected_entry_bytes, max_resident_bytes, nullptr) {}

Memtable::Memtable(size_t max_size, size_t expected_entry_bytes,
                   size_t max_resident_bytes, std::atomic<SlotId>* set_slots)
    : arena_(1u << 20, max_resident_bytes == 0 ? 0 : max_size),
      max_memtable_size_(max_size),
      max_resident_bytes_(max_resident_bytes) {
    // Slot array sized from the shard's BYTE budget, so it never grows and no
    // reader can ever have an entry moved under it. The shard budget is
    // AdaptiveSetBytes()/num_memtables (~4 MiB at --memtable-mb 32 with 8
    // shards), and 32 B is a conservative floor for an on-disk entry, so
    // budget/32 bounds the entries the byte limit can admit. Capacity is that
    // over the max load factor, rounded up to a power of two. The spare slots
    // are intentional: the compact page-rounded experiment raised production
    // occupancy to nearly 70% and regressed 1B load throughput by 3.45-6.15%.
    // Keeping occupancy near 36% makes the linear-probe lookup geometry cheap.
    // IsFull() also trips on slot occupancy, so exceeding capacity is
    // impossible rather than merely unlikely; an early rotation is harmless.
    const size_t cap = SlotCapacity(max_size, expected_entry_bytes);
    if (set_slots == nullptr) {
        owned_slots_ = MmapLargeVector<std::atomic<SlotId>>(
            cap, MmapLargeAllocator<std::atomic<SlotId>>("axiom-memtable-aux"));
        set_slots = owned_slots_.data();
    }
    slots_ = {set_slots, cap};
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
    if (max_resident_bytes_ != 0 &&
        ResidentBytesLocked() > max_resident_bytes_) {
        throw std::invalid_argument(
            "memtable resident limit is smaller than its fixed lookup structures");
    }
}

Memtable::~Memtable() {
    ReleaseRecordExtent();
}

size_t Memtable::MinimumResidentBytesForEntry(size_t max_size,
                                              size_t expected_entry_bytes,
                                              size_t key_bytes,
                                              size_t value_bytes,
                                              bool bounded_extent) {
    const size_t slots = SlotCapacity(max_size, expected_entry_bytes);
    const size_t max_records = RecordCapacity(max_size, slots);
    const size_t directories =
        (max_records + kRecordAdmissionSlack + kRecordsPerBlock - 1) /
        kRecordsPerBlock;
    const size_t arena_bytes =
        ArenaAllocationBytesForEntry(key_bytes, value_bytes, bounded_extent);
    size_t negative_filter = 0;
    if (NfEnabled()) {
        size_t bits = max_size / 8;
        if (bits < 4096) bits = 4096;
        negative_filter = ((bits + 63) / 64) * sizeof(std::atomic<uint64_t>);
    }
    return slots * sizeof(std::atomic<SlotId>) +
           directories * sizeof(std::atomic<MemSlot*>) +
           kRecordsPerBlock * sizeof(MemSlot) + arena_bytes +
           sizeof(MemtableRecord) + negative_filter;
}

size_t Memtable::ArenaAllocationBytesForEntry(size_t key_bytes,
                                              size_t value_bytes,
                                              bool bounded_extent) {
    key_bytes = StoredPayloadBytes(key_bytes);
    value_bytes = StoredPayloadBytes(value_bytes);
    if (key_bytes == std::numeric_limits<size_t>::max() ||
        value_bytes == std::numeric_limits<size_t>::max()) {
        return std::numeric_limits<size_t>::max();
    }
    if (bounded_extent) {
        if (key_bytes > std::numeric_limits<size_t>::max() - value_bytes)
            return std::numeric_limits<size_t>::max();
        const size_t bytes = key_bytes + value_bytes;
        if (bytes == 0) return 0;
        const long page_value = ::sysconf(_SC_PAGESIZE);
        const size_t page = page_value > 0
            ? static_cast<size_t>(page_value) : size_t{4096};
        if (bytes > std::numeric_limits<size_t>::max() - (page - 1))
            return std::numeric_limits<size_t>::max();
        return ((bytes + page - 1) / page) * page;
    }
    constexpr size_t slab = 1u << 20;
    bool have_current = false;
    size_t current_used = 0;
    size_t arena_bytes = 0;
    const auto account = [&](size_t n) {
        if (n == 0) return;
        if (n > slab / 2) {
            arena_bytes += n;
            return;
        }
        if (!have_current || current_used + n > slab) {
            arena_bytes += slab;
            have_current = true;
            current_used = 0;
        }
        current_used += n;
    };
    account(key_bytes);
    account(value_bytes);
    return arena_bytes;
}

void Memtable::Reset(size_t max_size, size_t expected_entry_bytes,
                     size_t max_resident_bytes) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    const size_t required_slots = SlotCapacity(max_size, expected_entry_bytes);
    if (owned_slots_.empty() && required_slots != slots_.size()) {
        throw std::invalid_argument("cannot resize a live set-owned slot array");
    }
    // Clearing slots is O(capacity) but capacity is a config constant, and it
    // must happen before the arena is released: a stale slot would point at
    // freed slab memory and a lock-free reader has no way to know.
    if (!prepared_for_pool_) {
        for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
    }
    // The recycler is process-global, so a later Database may use a different
    // hint. Resize in either direction while the object is dead; otherwise an
    // old conservative table silently defeats right-sizing for that instance.
    if (required_slots != slots_.size()) {
        owned_slots_ = MmapLargeVector<std::atomic<SlotId>>(
            required_slots,
            MmapLargeAllocator<std::atomic<SlotId>>("axiom-memtable-aux"));
        slots_ = {owned_slots_.data(), required_slots};
        for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
        slot_mask_ = required_slots - 1;
    }
    entries_ = 0;
    ReleaseRecordExtent();
    rec_count_ = 0;
    ResetOrderIndexLocked();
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
    max_resident_bytes_ = max_resident_bytes;
    full_.store(false, std::memory_order_relaxed);
    allocation_exhausted_.store(false, std::memory_order_relaxed);
    min_sequence_.store(UINT64_MAX, std::memory_order_relaxed);
    max_sequence_.store(0, std::memory_order_relaxed);
    NfInit(max_size);   // safe: holding rw_lock_ exclusively and the table is empty
    if (max_resident_bytes_ != 0 &&
        ResidentBytesLocked() > max_resident_bytes_) {
        throw std::invalid_argument(
            "memtable resident limit is smaller than its fixed lookup structures");
    }
    prepared_for_pool_ = false;
}

void Memtable::PrepareForPool() {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    if (prepared_for_pool_) return;
    for (auto& sl : slots_) sl.store(0, std::memory_order_relaxed);
    entries_ = 0;
    ReleaseRecordExtent();
    rec_count_ = 0;
    ResetOrderIndexLocked();
    for (size_t i = 0; i < rec_block_capacity_; ++i)
        rec_block_index_[i].store(nullptr, std::memory_order_relaxed);
    arena_.ReleaseSlabs();
    total_on_disk_size_ = 0;
    full_.store(false, std::memory_order_relaxed);
    allocation_exhausted_.store(false, std::memory_order_relaxed);
    min_sequence_.store(UINT64_MAX, std::memory_order_relaxed);
    max_sequence_.store(0, std::memory_order_relaxed);
    NfInit(max_memtable_size_);
    prepared_for_pool_ = true;
}

Memtable::PutResult Memtable::Put(const uint8_t* key, size_t key_len,
                                  const uint8_t* value, size_t value_len,
                                  uint64_t sequence_number) {
    if (key_len > UINT32_MAX || value_len > UINT32_MAX)
        return PutResult::kTooLarge;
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

    const auto record_sequence = [&] {
        uint64_t old_min = min_sequence_.load(std::memory_order_relaxed);
        while (sequence_number < old_min &&
               !min_sequence_.compare_exchange_weak(
                   old_min, sequence_number, std::memory_order_relaxed)) {}
        uint64_t old_max = max_sequence_.load(std::memory_order_relaxed);
        while (sequence_number > old_max &&
               !max_sequence_.compare_exchange_weak(
                   old_max, sequence_number, std::memory_order_relaxed)) {}
    };

    // Linear probe. Writers hold rw_lock_ exclusively so they never race each
    // other here; only the PUBLICATION has to be atomic, because readers walk
    // this array with no lock at all.
    const uint64_t h = MemSpanHash{}(probe);
    const uint32_t hash_tag = static_cast<uint32_t>(h);
    const auto copy_payload = [&](const uint8_t* bytes, size_t length,
                                  uint16_t& code) {
        if (length < MemtableSlot::kExtendedLength) {
            code = static_cast<uint16_t>(length);
            return arena_.Copy(bytes, length);
        }
        code = MemtableSlot::kExtendedLength;
        return arena_.CopyWithU32LengthPrefix(bytes, length);
    };
    size_t i = h & slot_mask_;
    for (;;) {
        const SlotId cur_id = slots_[i].load(std::memory_order_relaxed);
        if (cur_id == 0) {
            if (WouldExceedResidentLimit(true, key_len, value_len)) {
                allocation_exhausted_.store(true, std::memory_order_release);
                return entries_ == 0 ? PutResult::kTooLarge : PutResult::kFull;
            }
            record_sequence();
            // New entry: key and value both copied into the arena, then one
            // release-store publishes a fully-formed immutable record.
            auto [ns, ns_id] = NewRecord();
            ns->key = copy_payload(key, key_len, ns->key_len_code);
            ns->value = copy_payload(value, value_len, ns->value_len_code);
            ns->sequence_number = sequence_number;
            ns->hash_tag = hash_tag;
            slots_[i].store(ns_id, std::memory_order_release);
            // Ordered-scan visibility: a plain release store (writers are
            // serialised by rw_lock_, so no RMW is needed). See OrderIndex.
            published_records_.store(rec_count_, std::memory_order_release);
            ++entries_;
            total_on_disk_size_ += new_entry_size;
            PublishFullnessLocked();
            return PutResult::kInserted;
        }
        const MemSlot* cur = RecordForId(cur_id);
        const uint32_t cur_key_len = cur->key_len();
        if (cur->hash_tag == hash_tag && cur_key_len == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            if (WouldExceedResidentLimit(false, 0, value_len)) {
                allocation_exhausted_.store(true, std::memory_order_release);
                return PutResult::kFull;
            }
            record_sequence();
            // Update: a FRESH record replaces the slot. The superseded one stays
            // dead in the arena until Reset (bulk-freed), which is exactly the
            // pre-existing "updates replace" accounting; a reader holding the old
            // pointer sees the previous value, never a torn one.
            const uint32_t cur_value_len = cur->value_len();
            const size_t old_entry_size =
                VarintSize(cur_key_len) + cur_key_len +
                VarintSize(cur_value_len) + cur_value_len;
            auto [ns, ns_id] = NewRecord();
            ns->key = cur->key;                 // key bytes already in the arena
            ns->key_len_code = cur->key_len_code;
            ns->value = copy_payload(value, value_len, ns->value_len_code);
            ns->sequence_number = sequence_number;
            ns->hash_tag = hash_tag;
            slots_[i].store(ns_id, std::memory_order_release);
            published_records_.store(rec_count_, std::memory_order_release);
            total_on_disk_size_ = total_on_disk_size_ - old_entry_size + new_entry_size;
            PublishFullnessLocked();
            return PutResult::kInserted;
        }
        i = (i + 1) & slot_mask_;
    }
}

bool Memtable::Get(const uint8_t* key, size_t key_len,
                   std::vector<uint8_t>& value_out) const {
    if (key_len > UINT32_MAX) return false;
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
    const uint32_t hash_tag = static_cast<uint32_t>(h);
    size_t i = h & slot_mask_;
    for (;;) {
        // A null slot terminates the chain: there are no deletions, so nothing
        // can have been erased from the middle of a probe sequence.
        const SlotId cur_id = slots_[i].load(std::memory_order_acquire);
        if (cur_id == 0) return false;
        const MemSlot* cur = RecordForId(cur_id);
        if (cur->hash_tag == hash_tag && cur->key_len() == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            value_out.assign(cur->value, cur->value + cur->value_len());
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
    if (key_len > UINT32_MAX) return false;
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
    const uint32_t hash_tag = static_cast<uint32_t>(h);
    size_t i = h & slot_mask_;
    for (;;) {
        const SlotId cur_id = slots_[i].load(std::memory_order_acquire);
        if (cur_id == 0) return false;
        const MemSlot* cur = RecordForId(cur_id);
        if (cur->hash_tag == hash_tag && cur->key_len() == key_len &&
            (key_len == 0 || std::memcmp(cur->key, key, key_len) == 0)) {
            // Read the sequence BEFORE the value, and re-read the slot after, so a
            // concurrent in-place replacement cannot pair one record's seq with
            // another's bytes. Records are immutable once published, so a stable
            // pointer across the copy means the pair is self-consistent.
            const uint64_t seq = cur->sequence_number;
            value_out.assign(cur->value, cur->value + cur->value_len());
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

MemtableSnapshot Memtable::SnapshotSorted(size_t* max_key_length) const {
    MemtableSnapshot records(
        MmapLargeAllocator<MemtableRecord>("axiom-memtable-aux"));
    size_t maximum_key_length = 0;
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
            if (max_key_length != nullptr && p->key_len() > maximum_key_length)
                maximum_key_length = p->key_len();
        }
    }
    if (max_key_length != nullptr) *max_key_length = maximum_key_length;
    // MemtableRecord is one pointer, so sort it directly. The previous index
    // and gather buffers were retained per flush thread and dominated RSS.
    const size_t nrec = records.size();
    if (nrec < 2) return records;
    detail::SortByteKeyRecords(records.begin(), records.end(),
                              [](const MemtableRecord& record) { return record.key(); });
    return records;
}

std::shared_ptr<const Memtable::OrderIndexState>
Memtable::OrderIndex(size_t published_records, bool force) {
    auto state = std::atomic_load_explicit(&order_state_,
                                           std::memory_order_acquire);
    if (published_records <= (state ? state->indexed_records : 0)) return state;
    // Below the batch threshold the scan's tail filter handles the unindexed
    // records; rebuilding per scan measured 61M builds over 100M scans.
    if (!force && state &&
        published_records - state->indexed_records < kOrderBuildMinRecords)
        return state;

    // Never block on another builder: the caller can always fall back to a
    // linear filter of the unindexed records for this one call.
    std::unique_lock<std::mutex> build(order_build_mutex_, std::try_to_lock);
    if (!build.owns_lock()) return state;
    state = std::atomic_load_explicit(&order_state_, std::memory_order_acquire);
    const size_t covered = state ? state->indexed_records : 0;
    if (published_records <= covered) return state;

    auto next = std::make_shared<OrderIndexState>();
    if (state) next->runs = state->runs;   // shares the surviving run arrays
    const auto less = [this](const OrderEntry& a, const OrderEntry& b) {
        return EntryLess(a, b);
    };

    // Merge the tail while the last kOrderMergeFanout full runs sit at one
    // level, so a shard holds O(log N) runs.
    const auto merge_tail = [&]() {
        for (;;) {
            const size_t n = next->runs.size();
            if (n < kOrderMergeFanout) return;
            const uint8_t level = next->runs[n - 1].level;
            for (size_t i = n - kOrderMergeFanout; i < n; ++i)
                if (next->runs[i].level != level || next->runs[i].partial) return;
            size_t total = 0;
            for (size_t i = n - kOrderMergeFanout; i < n; ++i)
                total += next->runs[i].count;
            std::shared_ptr<OrderEntry[]> merged(new OrderEntry[total]);
            std::shared_ptr<OrderEntry[]> scratch(new OrderEntry[total]);
            OrderEntry* out = merged.get();
            OrderEntry* tmp = scratch.get();
            const OrderRun& first = next->runs[n - kOrderMergeFanout];
            std::copy(first.entries.get(), first.entries.get() + first.count, out);
            size_t out_count = first.count;
            for (size_t i = n - kOrderMergeFanout + 1; i < n; ++i) {
                const OrderRun& r = next->runs[i];
                std::merge(out, out + out_count, r.entries.get(),
                           r.entries.get() + r.count, tmp, less);
                out_count += r.count;
                std::swap(out, tmp);
            }
            if (out != merged.get()) std::swap(merged, scratch);
            OrderRun run;
            run.entries = std::move(merged);
            run.count = static_cast<uint32_t>(total);
            run.first_index = first.first_index;
            run.level = static_cast<uint8_t>(level + 1);
            next->runs.resize(n - kOrderMergeFanout);
            next->runs.push_back(std::move(run));
        }
    };

    // Build BLOCK BY BLOCK in index order: each full block of kOrderBlockRecords
    // consecutive records is sorted on its own and pushed, so a whole
    // unindexed shard costs O(n log block) plus the geometric merges, not a
    // pass over every remaining entry per block (the previous carve was
    // quadratic on the first scan after a load and produced a 30 s ramp at
    // 100M). The previous trailing partial run, if any, is absorbed into the
    // first block it belongs to; records past the last full block become the
    // new partial run.
    size_t block_first = covered;
    std::vector<OrderEntry> carry;
    if (!next->runs.empty() && next->runs.back().partial) {
        const OrderRun& p = next->runs.back();
        carry.assign(p.entries.get(), p.entries.get() + p.count);
        block_first = p.first_index;
        next->runs.pop_back();
    }
    std::vector<OrderEntry> block;
    block.reserve(kOrderBlockRecords);
    while (block_first + kOrderBlockRecords <= published_records) {
        const size_t block_end = block_first + kOrderBlockRecords;
        block.clear();
        // Records already in the carry are sorted; the rest of the block is
        // fresh and sorted here, then the two are merged.
        const size_t fresh_from = block_first + carry.size();
        for (size_t idx = fresh_from; idx < block_end; ++idx)
            block.push_back(EntryFor(idx));
        std::sort(block.begin(), block.end(), less);
        OrderRun run;
        run.entries = std::shared_ptr<OrderEntry[]>(new OrderEntry[kOrderBlockRecords]);
        std::merge(carry.begin(), carry.end(), block.begin(), block.end(),
                   run.entries.get(), less);
        carry.clear();
        run.count = static_cast<uint32_t>(kOrderBlockRecords);
        run.first_index = static_cast<uint32_t>(block_first);
        run.level = 0;
        run.partial = false;
        next->runs.push_back(std::move(run));
        merge_tail();
        block_first = block_end;
    }
    if (block_first < published_records) {
        // Partial trailing run: carry (sorted) merged with the fresh remainder.
        block.clear();
        for (size_t idx = block_first + carry.size(); idx < published_records; ++idx)
            block.push_back(EntryFor(idx));
        std::sort(block.begin(), block.end(), less);
        const size_t count = carry.size() + block.size();
        OrderRun run;
        run.entries = std::shared_ptr<OrderEntry[]>(new OrderEntry[count]);
        std::merge(carry.begin(), carry.end(), block.begin(), block.end(),
                   run.entries.get(), less);
        run.count = static_cast<uint32_t>(count);
        run.first_index = static_cast<uint32_t>(block_first);
        run.level = 0;
        run.partial = true;
        next->runs.push_back(std::move(run));
    }
    // Consolidate a small index into one run: one cursor per shard for scans.
    // The consolidated run carries a sentinel level so merge_tail never pairs
    // it with block runs; the next build appends blocks and consolidates again.
    {
        size_t total = 0;
        for (const OrderRun& r : next->runs) total += r.count;
        if (next->runs.size() > 1 && total <= kOrderConsolidateMax) {
            std::shared_ptr<OrderEntry[]> a(new OrderEntry[total]);
            std::shared_ptr<OrderEntry[]> b(new OrderEntry[total]);
            OrderEntry* out = a.get();
            OrderEntry* tmp = b.get();
            size_t n = 0;
            for (const OrderRun& r : next->runs) {
                std::merge(out, out + n, r.entries.get(), r.entries.get() + r.count,
                           tmp, less);
                n += r.count;
                std::swap(out, tmp);
            }
            OrderRun run;
            run.entries = (out == a.get()) ? a : b;
            run.count = static_cast<uint32_t>(total);
            run.first_index = 0;
            run.level = kOrderConsolidatedLevel;
            run.partial = false;
            next->runs.clear();
            next->runs.push_back(std::move(run));
        }
    }
    next->indexed_records = published_records;
    size_t bytes = 0;
    for (const OrderRun& r : next->runs) bytes += r.count * sizeof(OrderEntry);
    next->bytes = bytes;
    // Charged before publication so the shard's resident accounting never
    // lags the allocation it describes.
    order_index_bytes_.store(bytes, std::memory_order_relaxed);
    OrderIndexBuildCounter().fetch_add(1, std::memory_order_relaxed);
    std::atomic_store_explicit(
        &order_state_,
        std::shared_ptr<const OrderIndexState>(std::move(next)),
        std::memory_order_release);
    return std::atomic_load_explicit(&order_state_, std::memory_order_acquire);
}

size_t Memtable::GetSize() const {
    std::shared_lock<std::shared_mutex> lock(rw_lock_);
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
    m.order_index = order_index_bytes_.load(std::memory_order_relaxed);
    m.record_blocks = RecordAllocatedBytes();
    m.record_directory = rec_block_capacity_ * sizeof(std::atomic<MemSlot*>);
    m.negative_filter = nf_words_ * sizeof(std::atomic<uint64_t>);
    m.flush_snapshot_reservation = entries_ * sizeof(MemtableRecord);
    m.entries = entries_;
    return m;
}

MemtablePool::MemoryStats MemtablePool::GetMemoryStats() const {
    std::lock_guard<std::mutex> lock(m_);
    MemoryStats out;
    out.objects = pool_.size();
    for (const Memtable* memtable : pool_) {
        const auto m = memtable->GetMemoryUsage();
        out.arena_used += m.arena_used;
        out.arena_allocated += m.arena_allocated;
        out.slot_array += m.slot_array;
        out.record_blocks += m.record_blocks;
        out.record_directory += m.record_directory;
        out.negative_filter += m.negative_filter;
        out.entries += m.entries;
    }
    return out;
}

std::optional<std::pair<uint64_t, uint64_t>> Memtable::GetSequenceRange() const {
    const uint64_t lo = min_sequence_.load(std::memory_order_relaxed);
    if (lo == UINT64_MAX) return std::nullopt;
    return std::make_pair(lo, max_sequence_.load(std::memory_order_relaxed));
}

void Memtable::PublishFullnessLocked() {
    // Called only under the writer lock. Publish one summary bit instead of
    // racing admission threads against the arena cursor and accounting fields.
    // Under same-key update churn the arena includes dead value versions, so
    // fullness remains the maximum of logical on-disk bytes and arena bytes.
    const size_t footprint = std::max(total_on_disk_size_, arena_.Used());
    const bool is_full =
        footprint >= max_memtable_size_ ||
        entries_ >= static_cast<size_t>(slots_.size() * kMaxLoad) ||
        rec_count_ >= max_record_count_;
    full_.store(is_full, std::memory_order_release);
}

bool Memtable::IsFull() const {
    return allocation_exhausted_.load(std::memory_order_acquire) ||
           full_.load(std::memory_order_acquire);
}

// MemtableSet implementation

MemtableSet::MemtableSet(size_t num_memtables, size_t max_size,
                         size_t expected_entry_bytes,
                         size_t max_resident_bytes,
                         MemtableBudgetController::Reservation reservation,
                         size_t flush_workspace_bytes)
    : resident_reservation_(std::move(reservation)),
      flush_workspace_bytes_(flush_workspace_bytes),
      shard_owners_(new std::atomic<uint64_t>[num_memtables]),
      lease_epoch_(NextMemtableSetEpoch()),
      is_locked_(false),
      num_memtables_(num_memtables) {

    if (flush_workspace_bytes_ != 0 &&
        (!resident_reservation_ || num_memtables == 0 ||
         flush_workspace_bytes_ >= resident_reservation_.bytes() ||
         max_resident_bytes == 0 || max_resident_bytes >
             (resident_reservation_.bytes() - flush_workspace_bytes_) /
                 num_memtables)) {
        throw std::invalid_argument("flush workspace is not funded by the set reservation");
    }

    for (size_t i = 0; i < num_memtables; ++i)
        shard_owners_[i].store(0, std::memory_order_relaxed);
    memtables_.reserve(num_memtables);
    const size_t slots_per_shard = SlotCapacity(max_size, expected_entry_bytes);
    if (resident_reservation_ && max_resident_bytes != 0 && num_memtables > 1) {
        if (num_memtables > std::numeric_limits<size_t>::max() / slots_per_shard)
            throw std::bad_array_new_length();
        set_slots_ = MmapLargeVector<std::atomic<Memtable::SlotId>>(
            num_memtables * slots_per_shard,
            MmapLargeAllocator<std::atomic<Memtable::SlotId>>("axiom-memtable-aux"));
    }
    try {
        for (size_t i = 0; i < num_memtables; ++i) {
            std::unique_ptr<Memtable> m;
            if (!set_slots_.empty()) {
                m.reset(new Memtable(max_size, expected_entry_bytes,
                    max_resident_bytes, set_slots_.data() + i * slots_per_shard));
            } else {
                m.reset(MemtablePool::Instance().Get());
                if (m) m->Reset(max_size, expected_entry_bytes, max_resident_bytes);
                else m.reset(new Memtable(max_size, expected_entry_bytes,
                                          max_resident_bytes));
            }
            memtables_.push_back(m.get());
            m.release();
        }
    } catch (...) {
        for (Memtable* m : memtables_) delete m;
        throw;
    }
}

void MemtablePool::SetCapCount(size_t n) {
    std::vector<Memtable*> victims;
    {
        std::lock_guard<std::mutex> lock(m_);
        cap_ = n;
        while (pool_.size() > cap_) {
            victims.push_back(pool_.back());
            pool_.pop_back();
        }
    }
    for (Memtable* memtable : victims) delete memtable;
}

MemtableSet::~MemtableSet() {
    // Shed generation-owned payload before recycling the fixed lookup
    // structures. Sets die only after their run's metadata publishes, so there
    // are no concurrent users here.
    for (Memtable* memtable : memtables_) {
        if (!set_slots_.empty()) {
            // Borrowed views must never escape into the process-global pool.
            // Reader/writer grace has already completed. There is no reason
            // to clear lookup arrays that are about to be destroyed together.
            delete memtable;
            continue;
        }
        memtable->PrepareForPool();
        if (!MemtablePool::Instance().Put(memtable)) {
            delete memtable;
        }
    }
    memtables_.clear();
}

Memtable* MemtableSet::SelectMemtable(size_t writer_slot) {
    // Return nullptr immediately if set is locked
    if (is_locked_.load(std::memory_order_acquire)) {
        return nullptr;
    }

    ObserveWriter(writer_slot);

    struct Cursor {
        uint64_t epoch = 0;
        size_t shard = std::numeric_limits<size_t>::max();
        bool reported_miss = false;
    };
    static thread_local Cursor cursor;
    if (cursor.epoch != lease_epoch_) {
        cursor.epoch = lease_epoch_;
        cursor.shard = std::numeric_limits<size_t>::max();
        cursor.reported_miss = false;
    }

    if (cursor.shard < num_memtables_) {
        Memtable* current = memtables_[cursor.shard];
        if (!current->IsFull()) return current;
        cursor.shard = std::numeric_limits<size_t>::max();
    }

    const uint64_t owner = static_cast<uint64_t>(writer_slot) + 1;
    const size_t start = writer_slot % num_memtables_;

    // Recover an existing lease first. This is normally hit only if a caller
    // revisits a generation after its TLS cursor observed another database.
    for (size_t step = 0; step < num_memtables_; ++step) {
        const size_t idx = (start + step) % num_memtables_;
        if (shard_owners_[idx].load(std::memory_order_relaxed) == owner &&
            !memtables_[idx]->IsFull()) {
            cursor.shard = idx;
            return memtables_[idx];
        }
    }

    // Claim a free shard on demand. Owners are never released within a live
    // generation: after a shard fills, the writer claims another. Thus at most
    // one writer touches every shard while spare shards exist, with no shared
    // scheduling counter and no lock-line migration.
    for (size_t step = 0; step < num_memtables_; ++step) {
        const size_t idx = (start + step) % num_memtables_;
        Memtable* memtable = memtables_[idx];
        if (memtable->IsFull()) continue;
        uint64_t unowned = 0;
        if (shard_owners_[idx].compare_exchange_strong(
                unowned, owner, std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            leased_shards_.fetch_add(1, std::memory_order_relaxed);
            cursor.shard = idx;
            return memtable;
        }
    }

    // No unowned non-full shard remains. Keep the fallback sticky instead of
    // moving it on every Put, and record one miss for diagnostics. This can
    // mean true writer oversubscription or merely an uneven generation tail;
    // the next-generation controller therefore uses the writer census rather
    // than this ambiguous event as its capacity signal.
    if (!cursor.reported_miss) {
        lease_misses_.fetch_add(1, std::memory_order_relaxed);
        cursor.reported_miss = true;
    }
    for (size_t step = 0; step < num_memtables_; ++step) {
        const size_t idx = (start + step) % num_memtables_;
        Memtable* memtable = memtables_[idx];
        if (!memtable->IsFull()) {
            cursor.shard = idx;
            return memtable;
        }
    }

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

std::shared_ptr<const MemtableSet::MergedOrderIndex> MemtableSet::MergedOrder() {
    auto cur = std::atomic_load_explicit(&merged_order_, std::memory_order_acquire);
    if (cur) return cur;
    // Only a sealed, writer-drained set has final contents.
    if (!is_locked_.load(std::memory_order_acquire) ||
        inflight_writers_.load(std::memory_order_acquire) != 0)
        return nullptr;
    std::unique_lock<std::mutex> lk(merged_build_mutex_, std::try_to_lock);
    if (!lk.owns_lock()) return nullptr;
    cur = std::atomic_load_explicit(&merged_order_, std::memory_order_acquire);
    if (cur) return cur;
    struct Src {
        const Memtable* mt;
        uint16_t shard;
        const Memtable::OrderEntry* p;
        const Memtable::OrderEntry* e;
    };
    std::vector<Src> srcs;
    auto idx = std::make_shared<MergedOrderIndex>();
    size_t total = 0;
    for (size_t s = 0; s < memtables_.size(); ++s) {
        Memtable* mt = memtables_[s];
        const size_t published = mt->PublishedRecordCount();
        if (published == 0) continue;
        auto st = mt->OrderIndex(published, /*force=*/true);
        if (!st || st->indexed_records < published) return nullptr;  // builder busy; retry later
        for (const Memtable::OrderRun& r : st->runs) {
            if (r.count == 0) continue;
            srcs.push_back({mt, static_cast<uint16_t>(s), r.entries.get(),
                            r.entries.get() + r.count});
            total += r.count;
        }
        idx->keep.push_back(std::move(st));
    }
    idx->entries.reserve(total);
    // "later" = greater key, or equal key with the older sequence (newest first).
    auto later = [](const Src& x, const Src& y) -> bool {
        const Memtable::OrderEntry& a = *x.p;
        const Memtable::OrderEntry& b = *y.p;
        if (a.prefix != b.prefix) return a.prefix > b.prefix;
        const MemtableSlot* ra = x.mt->RecordAtIndex(static_cast<size_t>(a.id) - 1);
        const MemtableSlot* rb = y.mt->RecordAtIndex(static_cast<size_t>(b.id) - 1);
        const MemSpan ka{ra->key, ra->key_len()};
        const MemSpan kb{rb->key, rb->key_len()};
        if (MemSpanLess(kb, ka)) return true;
        if (MemSpanLess(ka, kb)) return false;
        return ra->sequence_number < rb->sequence_number;
    };
    std::vector<size_t> heap;
    heap.reserve(srcs.size());
    for (size_t i = 0; i < srcs.size(); ++i) heap.push_back(i);
    auto cmp = [&](size_t x, size_t y) { return later(srcs[x], srcs[y]); };  // max-heap on "earlier"
    std::make_heap(heap.begin(), heap.end(), cmp);
    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), cmp);
        const size_t i = heap.back();
        heap.pop_back();
        Src& s = srcs[i];
        idx->entries.push_back(MergedEntry{s.p->prefix, s.p->id, s.shard, 0});
        if (++s.p != s.e) {
            heap.push_back(i);
            std::push_heap(heap.begin(), heap.end(), cmp);
        }
    }
    std::shared_ptr<const MergedOrderIndex> done(std::move(idx));
    std::atomic_store_explicit(&merged_order_, done, std::memory_order_release);
    return done;
}
bool MemtableSet::AreAllFull() const {
    for (const auto& memtable : memtables_) {
        if (!memtable->IsFull()) {
            return false;
        }
    }
    return true;
}

Memtable::MemoryUsage MemtableSet::GetMemoryUsage() const {
    Memtable::MemoryUsage total;
    for (const Memtable* m : memtables_) total += m->GetMemoryUsage();
    total.flush_workspace_reservation = flush_workspace_bytes_;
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
