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
    return sizeof(BatchAppendState) + slots * sizeof(std::atomic<SlotId>) +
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
    sequence_base_ = 0;
    rec_count_ = 0;
    history_first_record_ = SIZE_MAX;
    history_head_count_ = 0;
    history_read_before_ = UINT64_MAX;
    history_protected_.store(false, std::memory_order_relaxed);
    has_merge_operands_.store(false, std::memory_order_relaxed);
    ResetOrderIndexLocked();
    max_record_count_ = RecordCapacity(max_size, required_slots);
    range_tombstones_ = {};
    range_workspace_bytes_ = 0;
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
    sequence_base_ = 0;
    range_tombstones_ = {};
    range_workspace_bytes_ = 0;
    rec_count_ = 0;
    history_first_record_ = SIZE_MAX;
    history_head_count_ = 0;
    history_read_before_ = UINT64_MAX;
    history_protected_.store(false, std::memory_order_relaxed);
    has_merge_operands_.store(false, std::memory_order_relaxed);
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
                                  uint64_t sequence_number, RecordType type) {
    return PutImpl<false>(key, key_len, value, value_len, sequence_number, type,
                          nullptr, nullptr);
}

Memtable::PutResult Memtable::TryPut(const uint8_t* key, size_t key_len,
                                     const uint8_t* value, size_t value_len,
                                     uint64_t sequence_number, RecordType type,
                                     TryAdmission admission, void* context) {
    return PutImpl<true>(key, key_len, value, value_len, sequence_number, type,
                         admission, context);
}

template<bool NoSlowdown>
Memtable::PutResult Memtable::PutImpl(const uint8_t* key, size_t key_len,
                                      const uint8_t* value, size_t value_len,
                                      uint64_t sequence_number, RecordType type,
                                      TryAdmission admission, void* context) {
    if (key_len > UINT32_MAX || value_len > UINT32_MAX ||
        sequence_number > kMaxRecordSequence || (IsDeletion(type) && value_len != 0))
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
        if constexpr (NoSlowdown) return PutResult::kBusy;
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

    if (type == RecordType::kMerge && !HasMergeOperands()) {
        // A deferred operand needs the old head as its base, even with no
        // snapshots. Mark before admission so every subsequent history pointer
        // is charged against this table's existing resident allowance.
        if (max_resident_bytes_ != 0)
            ProtectHistoryLocked(min_sequence_.load(std::memory_order_relaxed) == UINT64_MAX ? 0 :
                max_sequence_.load(std::memory_order_relaxed) + sequence_base_ + 1);
        has_merge_operands_.store(true, std::memory_order_release);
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
            if constexpr (NoSlowdown)
                if (admission && !admission(context)) return PutResult::kBusy;
            // New entry: key and value both copied into the arena, then one
            // release-store publishes a fully-formed immutable record. Finish
            // fallible payload allocation before extending the record log:
            // history scans must never encounter a half-constructed slot.
            uint16_t key_code, value_code;
            const auto* stored_key = copy_payload(key, key_len, key_code);
            const auto* stored_value = copy_payload(value, value_len, value_code);
            auto [ns, ns_id] = NewRecord();
            ns->key = stored_key;
            ns->value = stored_value;
            ns->key_len_code = key_code;
            ns->value_len_code = value_code;
            ns->sequence_number = PackRecordSequence(sequence_number, type);
            ns->hash_tag = hash_tag;
            record_sequence();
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
            // Keep the immutable history even when an older reservation
            // arrives late, but never replace the latest-value hash slot.
            const bool becomes_latest = cur->sequence() <= sequence_number;
            if (WouldExceedResidentLimit(false, 0, value_len)) {
                allocation_exhausted_.store(true, std::memory_order_release);
                return PutResult::kFull;
            }
            if constexpr (NoSlowdown)
                if (admission && !admission(context)) return PutResult::kBusy;
            // Update: a FRESH record replaces the slot. The superseded one stays
            // dead in the arena until Reset (bulk-freed), which is exactly the
            // pre-existing "updates replace" accounting; a reader holding the old
            // pointer sees the previous value, never a torn one.
            const uint32_t cur_value_len = cur->value_len();
            const size_t old_entry_size =
                VarintSize(cur_key_len) + cur_key_len +
                VarintSize(cur_value_len) + cur_value_len;
            uint16_t value_code;
            const auto* stored_value = copy_payload(value, value_len, value_code);
            auto [ns, ns_id] = NewRecord();
            ns->key = cur->key;                 // key bytes already in the arena
            ns->key_len_code = cur->key_len_code;
            ns->value = stored_value;
            ns->value_len_code = value_code;
            ns->sequence_number = PackRecordSequence(sequence_number, type);
            ns->hash_tag = hash_tag;
            record_sequence();
            if (becomes_latest) slots_[i].store(ns_id, std::memory_order_release);
            published_records_.store(rec_count_, std::memory_order_release);
            if (becomes_latest)
                total_on_disk_size_ = total_on_disk_size_ - old_entry_size + new_entry_size;
            PublishFullnessLocked();
            return PutResult::kInserted;
        }
        i = (i + 1) & slot_mask_;
    }
}

Memtable::BatchAppend::~BatchAppend() {
    while (head_) {
        Memtable& table = *head_;
        head_ = table.batch_append_.next;
        if (!published_) {
            table.rec_count_ = table.batch_append_.first_record;
            table.arena_.Rewind(table.batch_append_.arena);
            table.allocation_exhausted_.store(table.batch_append_.was_exhausted,
                                               std::memory_order_release);
            // Record extent pages touched by preparation remain charged until
            // this generation retires, even though its private log is rewound.
        }
        table.rw_lock_.unlock();
    }
}

Memtable::PutResult Memtable::BatchAppend::Prepare(
    Memtable& table, const uint8_t* key, size_t key_len,
    const uint8_t* value, size_t value_len, uint64_t ordinal,
    RecordType type, bool has_merges, bool no_slowdown) {
    bool owned = false;
    for (auto* p = head_; p; p = p->batch_append_.next)
        if (p == &table) { owned = true; break; }
    if (!owned) {
        if (no_slowdown) {
            if (!table.rw_lock_.try_lock()) return PutResult::kBusy;
        } else {
            table.rw_lock_.lock();
        }
        table.batch_append_ = {table.arena_.Save(), head_, table.rec_count_, 0,
            table.allocation_exhausted_.load(std::memory_order_relaxed), has_merges};
        head_ = &table;
        // Mark only previously published heads, before adding private records.
        // Failed preparation may conservatively retain these anchors but can
        // never leave a history boundary beyond the rewound log.
        if (has_merges && table.max_resident_bytes_ != 0)
            table.ProtectHistoryLocked(table.min_sequence_.load(std::memory_order_relaxed) == UINT64_MAX
                ? 0 : table.max_sequence_.load(std::memory_order_relaxed) + 1);
    }
    if (key_len > UINT32_MAX || value_len > UINT32_MAX || ordinal > kMaxRecordSequence ||
        (IsDeletion(type) && value_len != 0)) return PutResult::kTooLarge;
    const size_t private_count = table.rec_count_ - table.batch_append_.first_record;
    const size_t stored_key = StoredPayloadAllocationBytes(key_len);
    const size_t stored_value = StoredPayloadAllocationBytes(value_len);
    const size_t logical = VarintSize(static_cast<uint32_t>(key_len)) + key_len +
                          VarintSize(static_cast<uint32_t>(value_len)) + value_len;
    const size_t arena_growth = table.arena_.AdditionalAllocationBytes(stored_key, stored_value);
    const size_t record_growth = table.rec_count_ / kRecordsPerBlock >= table.allocated_record_blocks_
        ? kRecordsPerBlock * sizeof(MemSlot) : 0;
    // Conservatively fund each private record as a distinct new key until
    // publication resolves same-key operations. No private hash overlay or
    // per-record transaction metadata is needed.
    const size_t candidates = table.history_first_record_ == SIZE_MAX
        ? table.entries_ + private_count + 1 : table.SnapshotCandidateCountLocked() + 1;
    const bool exceeds = arena_growth == SIZE_MAX ||
        table.rec_count_ >= table.max_record_count_ ||
        table.entries_ + private_count + 1 > static_cast<size_t>(table.slots_.size() * kMaxLoad) ||
        logical > table.max_memtable_size_ ||
        table.batch_append_.logical_bytes + logical > table.max_memtable_size_ -
            std::min(table.total_on_disk_size_, table.max_memtable_size_) ||
        stored_key + stored_value > table.max_memtable_size_ -
            std::min(table.arena_.Used(), table.max_memtable_size_) ||
        (table.max_resident_bytes_ != 0 &&
            table.AdmissionResidentBytesLocked(table.rec_count_ + 1) + arena_growth + record_growth +
                candidates * sizeof(MemtableRecord) + table.range_workspace_bytes_ >
                    table.max_resident_bytes_);
    if (exceeds) {
        table.allocation_exhausted_.store(true, std::memory_order_release);
        return PutResult::kFull;
    }
    const auto copy = [&](const uint8_t* bytes, size_t length, uint16_t& code) {
        code = static_cast<uint16_t>(std::min<size_t>(length, MemSlot::kExtendedLength));
        return length < MemSlot::kExtendedLength ? table.arena_.Copy(bytes, length)
                                               : table.arena_.CopyWithU32LengthPrefix(bytes, length);
    };
    uint16_t key_code, value_code;
    const auto* copied_key = copy(key, key_len, key_code);
    const auto* copied_value = copy(value, value_len, value_code);
    auto [record, id] = table.NewRecord();
    (void)id;
    record->key = copied_key;
    record->value = copied_value;
    record->key_len_code = key_code;
    record->value_len_code = value_code;
    record->hash_tag = static_cast<uint32_t>(MemSpanHash{}({key, static_cast<uint32_t>(key_len)}));
    record->sequence_number = PackRecordSequence(ordinal, type);
    table.batch_append_.logical_bytes += logical;
    return PutResult::kInserted;
}

void Memtable::BatchAppend::Publish(uint64_t sequence_base) noexcept {
    for (auto* p = head_; p; p = p->batch_append_.next) {
        Memtable& table = *p;
        uint64_t minimum = table.min_sequence_.load(std::memory_order_relaxed);
        uint64_t maximum = table.max_sequence_.load(std::memory_order_relaxed);
        if (table.batch_append_.has_merges)
            table.has_merge_operands_.store(true, std::memory_order_release);
        for (size_t n = table.batch_append_.first_record; n < table.rec_count_; ++n) {
            auto* record = table.record_extent_ + n;
            const uint64_t sequence = sequence_base + record->sequence();
            record->sequence_number = PackRecordSequence(sequence, record->type());
            minimum = std::min(minimum, sequence);
            maximum = std::max(maximum, sequence);
            const MemSpan key{record->key, record->key_len()};
            const uint64_t hash = MemSpanHash{}(key);
            if (NfEnabled()) table.NfSet(hash);
            size_t slot = hash & table.slot_mask_;
            for (;;) {
                const SlotId old_id = table.slots_[slot].load(std::memory_order_relaxed);
                const MemSlot* old = old_id ? table.RecordForId(old_id) : nullptr;
                if (!old || (old->hash_tag == record->hash_tag && old->key_len() == key.len &&
                    (key.len == 0 || std::memcmp(old->key, key.data, key.len) == 0))) {
                    if (!old) ++table.entries_;
                    else table.total_on_disk_size_ -= VarintSize(old->key_len()) + old->key_len() +
                                                      VarintSize(old->value_len()) + old->value_len();
                    table.total_on_disk_size_ += VarintSize(record->key_len()) + record->key_len() +
                                                VarintSize(record->value_len()) + record->value_len();
                    table.slots_[slot].store(static_cast<SlotId>(n + 1), std::memory_order_release);
                    break;
                }
                slot = (slot + 1) & table.slot_mask_;
            }
        }
        table.min_sequence_.store(minimum, std::memory_order_relaxed);
        table.max_sequence_.store(maximum, std::memory_order_relaxed);
        table.published_records_.store(table.rec_count_, std::memory_order_release);
        table.PublishFullnessLocked();
    }
    published_ = true;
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
            if (IsDeletion(cur->type())) { value_out.clear(); return false; }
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
                          uint64_t& seq_out, RecordType* type_out) const {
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
            const uint64_t seq = cur->sequence();
            value_out.assign(cur->value, cur->value + cur->value_len());
            if (slots_[i].load(std::memory_order_acquire) == cur_id) {
                seq_out = sequence_base_ + seq;
                if (type_out) *type_out = cur->type();
                return true;
            }
            // Slot was replaced mid-copy: retry this index, which now holds the
            // newer record (probe chains never move an existing key).
            continue;
        }
        i = (i + 1) & slot_mask_;
    }
}

uint64_t Memtable::LatestSequence(MemSpan key, uint64_t hash) const {
    if (!NfMaybePresent(hash)) {
        NfSkip().fetch_add(1, std::memory_order_relaxed);
        return UINT64_MAX;
    }
#if AXIOM_INSTRUMENT
    ++MyCounters().sh_acq;
#endif
    const uint32_t tag = static_cast<uint32_t>(hash);
    size_t slot = hash & slot_mask_;
    for (;;) {
        const SlotId id = slots_[slot].load(std::memory_order_acquire);
        if (id == 0) return UINT64_MAX;
        const auto* record = RecordForId(id);
        if (record->hash_tag == tag && record->key_len() == key.len &&
            (key.len == 0 || std::memcmp(record->key, key.data, key.len) == 0))
            // The acquired record is immutable until owner quiescence. No
            // value access or ordered-history construction is necessary.
            return Sequence(*record);
        slot = (slot + 1) & slot_mask_;
    }
}

bool Memtable::FindLatestBatch(const MemSpan* keys, const uint64_t* hashes,
                                size_t count, const MemtableSlot** results) const {
    if (count == 0) return true;
    if (count > kLatestProbeBatch || !keys || !hashes || !results) return false;
    std::array<bool, kLatestProbeBatch> eligible;
    for (size_t i = 0; i < count; ++i) {
        eligible[i] = NfMaybePresent(hashes[i]);
        if (!eligible[i]) NfSkip().fetch_add(1, std::memory_order_relaxed);
#if AXIOM_INSTRUMENT
        else ++MyCounters().sh_acq;
#endif
    }
    return ProbeLatestBatch(keys, hashes, count, slot_mask_, eligible.data(), results,
        [this](size_t slot) { return slots_[slot].load(std::memory_order_acquire); },
        [this](SlotId id) { return RecordForId(id); },
        [this](size_t slot) { __builtin_prefetch(&slots_[slot], 0, 1); },
        [this](SlotId id) {
            const size_t index = static_cast<size_t>(id - 1);
            __builtin_prefetch(&rec_block_index_[index / kRecordsPerBlock], 0, 1);
        },
        [](const MemtableSlot* record) { __builtin_prefetch(record, 0, 1); },
        [](const uint8_t* key) { __builtin_prefetch(key, 0, 1); });
}

bool Memtable::GetAtSequence(const uint8_t* key, size_t key_len, uint64_t read_sequence,
                             std::vector<uint8_t>& value_out, uint64_t& seq_out,
                             RecordType* type_out) const {
    if (!GetWithSeq(key, key_len, value_out, seq_out, type_out)) return false;
    if (seq_out <= read_sequence) return true;
    if (read_sequence < sequence_base_) { value_out.clear(); return false; }
    read_sequence -= sequence_base_;

    const size_t published = PublishedRecordCount();
    // The index accounts for every live allocation within the same resident
    // budget as records and flush workspace. A refused build leaves a readable
    // old index plus an immutable tail.
    const auto index = const_cast<Memtable*>(this)->OrderIndex(published);
    const MemSpan probe{key, static_cast<uint32_t>(key_len)};
    const uint64_t prefix = KeyPrefix(key, static_cast<uint32_t>(key_len));
    const MemtableSlot* best = nullptr;
    if (index) {
        for (const auto& run : index->runs) {
            const OrderEntry* begin = run.entries.get();
            const OrderEntry* end = begin + run.count;
            const auto* entry = std::lower_bound(begin, end, probe,
                [&](const OrderEntry& candidate, const MemSpan& query) {
                    return EntryKeyBelow(candidate, prefix, query);
                });
            for (; entry != end; ++entry) {
                const auto* record = RecordForId(entry->id);
                if (record->key_len() != key_len ||
                    (key_len != 0 && std::memcmp(record->key, key, key_len) != 0)) break;
                if (record->sequence() <= read_sequence) {
                    if (!best || record->sequence() > best->sequence()) best = record;
                    break; // This run orders equal keys newest first.
                }
            }
        }
    }
    // Another reader may be building the ordered index. Its unindexed tail
    // remains directly readable under the captured publication boundary.
    for (size_t i = index ? index->indexed_records : 0; i < published; ++i) {
        const auto* record = RecordAtIndex(i);
        if (record->sequence() <= read_sequence &&
            (!best || record->sequence() > best->sequence()) &&
            record->key_len() == key_len &&
            (key_len == 0 || std::memcmp(record->key, key, key_len) == 0))
            best = record;
    }
    if (!best) { value_out.clear(); return false; }
    value_out.assign(best->value, best->value + best->value_len());
    seq_out = Sequence(*best);
    if (type_out) *type_out = best->type();
    return true;
}

MemtableSnapshot Memtable::SnapshotSorted(size_t* max_key_length) const {
    if (HasMergeOperands()) return SnapshotSortedWithHistory(VersionRetention{}, max_key_length);
    MemtableSnapshot records(
        MmapLargeAllocator<MemtableRecord>("axiom-memtable-aux"));
    records.sequence_base = sequence_base_;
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

void Memtable::ProtectSnapshotBoundary(uint64_t read_before) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    const auto range = GetSequenceRange();
    if (range && range->second >= read_before)
        throw std::logic_error("memtable snapshot boundary precedes installed writes");
    if (history_first_record_ != SIZE_MAX) {
        if (read_before < history_read_before_)
            throw std::logic_error("memtable snapshot boundaries moved backwards");
        return;
    }
    ProtectHistoryLocked(read_before);
}

void Memtable::ProtectHistoryLocked(uint64_t read_before) {
    if (history_first_record_ != SIZE_MAX) return;
    for (const auto& slot : slots_) {
        const SlotId id = slot.load(std::memory_order_acquire);
        if (id != 0) const_cast<MemSlot*>(RecordForId(id))->MarkHistoryAnchor();
    }
    history_first_record_ = rec_count_;
    history_head_count_ = entries_;
    history_read_before_ = read_before;
    history_protected_.store(true, std::memory_order_release);
}

MemtableSnapshot Memtable::SnapshotSortedWithHistory(
    const VersionRetention& retention, size_t* max_key_length) const {
    const bool merges = HasMergeOperands();
    if (!retention.NeedsHistory() && !merges) return SnapshotSorted(max_key_length);
    MemtableSnapshot records(MmapLargeAllocator<MemtableRecord>("axiom-memtable-aux"));
    records.sequence_base = sequence_base_;
    size_t maximum_key_length = 0;
    {
        std::shared_lock<std::shared_mutex> lock(rw_lock_);
        const auto range = GetSequenceRange();
        // Without a snapshot inside this immutable sequence envelope, its
        // heads suffice. Any future snapshot is fenced after these writes.
        // An unfinished older writer still protects tombstone GC separately.
        if (!merges && max_resident_bytes_ != 0 && (!range ||
            !retention.HasSnapshotInside(range->first, range->second))) {
            lock.unlock();
            return SnapshotSorted(max_key_length);
        }
        if (max_resident_bytes_ != 0 && history_first_record_ == SIZE_MAX)
            throw std::logic_error("bounded history flush lacks snapshot protection");
        if (history_first_record_ != SIZE_MAX && range && history_read_before_ != 0 &&
            retention.HasSnapshotInside(range->first, history_read_before_ - 1))
            throw std::logic_error("snapshot predates protected memtable history");
        records.reserve(history_first_record_ == SIZE_MAX ? rec_count_ : SnapshotCandidateCountLocked());
        for (size_t i = 0; i < rec_count_; ++i) {
            const auto* record = RecordAtIndex(i);
            if (history_first_record_ != SIZE_MAX && i < history_first_record_ &&
                !record->history_anchor()) continue;
            records.push_back(MemtableRecord{record});
            maximum_key_length = std::max<size_t>(maximum_key_length, record->key_len());
        }
    }
    if (max_key_length) *max_key_length = maximum_key_length;
    detail::SortByteKeyRecords(records.begin(), records.end(),
                              [](const MemtableRecord& record) { return record.key(); });
    size_t output = 0;
    for (size_t first = 0; first < records.size();) {
        size_t last = first + 1;
        const MemSpan key = records[first].key();
        while (last < records.size() && records[last].key().len == key.len &&
               (key.len == 0 || std::memcmp(records[last].key().data, key.data, key.len) == 0))
            ++last;
        std::sort(records.begin() + first, records.begin() + last,
                  [](const MemtableRecord& a, const MemtableRecord& b) {
                      return a.sequence_number() > b.sequence_number();
                  });
        VersionRetention::Cursor versions(retention);
        for (size_t i = first; i < last; ++i)
            if (versions.Keep(records.Sequence(records[i]), records[i].type())) records[output++] = records[i];
        first = last;
    }
    records.resize(output);
    return records;
}

std::shared_ptr<const Memtable::OrderIndexState>
Memtable::OrderIndex(size_t published_records, bool force, bool allow_build) {
    auto state = std::atomic_load_explicit(&order_state_,
                                           std::memory_order_acquire);
    if (!allow_build) return state;
    // Publish immutable fresh pieces instead of leaving a full block's tail
    // to be filtered again by every bounded scan. Existing pieces are shared;
    // their arrays change only at a geometric merge, never at the next append.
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
    if (published_records <= covered ||
        (!force && state && published_records - covered < kOrderBuildMinRecords))
        return state;

    try {
        const auto allocate_entries = [this](size_t count) {
            OrderAllocator<OrderEntry> allocator(this);
            auto* entries = allocator.allocate(count);
            for (size_t i = 0; i < count; ++i) ::new (entries + i) OrderEntry;
            return std::shared_ptr<OrderEntry[]>(entries,
                [allocator, count](OrderEntry* memory) mutable { allocator.deallocate(memory, count); },
                allocator);
        };
        auto next = std::allocate_shared<OrderIndexState>(OrderAllocator<OrderIndexState>(this), this);
        // Shares the surviving run arrays. Size the run vector once for this
        // build's fresh pieces (merges only shrink it), so its bytes match the
        // per-piece slots admission funds rather than a doubled capacity.
        next->runs.reserve((state ? state->runs.size() : 0) +
            (published_records - covered + kOrderBlockRecords - 1) / kOrderBlockRecords);
        if (state) next->runs.assign(state->runs.begin(), state->runs.end());
        const auto less = [this](const OrderEntry& a, const OrderEntry& b) {
            return EntryLess(a, b);
        };

        // A size class is derived from the actual record count, in the
        // existing merge fanout. Classes decrease from oldest to newest and
        // fewer than fanout runs may occupy a class. A published run therefore
        // participates in a merge only when its class increases. In particular,
        // a tiny append never recopies the already published growing prefix.
        const auto level_for = [](size_t count) {
            uint8_t level = 0;
            while (count >= kOrderMergeFanout) {
                count /= kOrderMergeFanout;
                ++level;
            }
            return level;
        };
        // Fresh pieces must never wait for a geometric merge. Near the end of a
        // memtable's life the merge scratch (two arrays of the merged size) no
        // longer fits the resident budget while small pieces still do; a merge
        // that does not fit is skipped and its runs stay separate. The previous
        // all-or-nothing build threw from the charged allocator and published
        // nothing, so every later scan retried, threw again and linearly
        // filtered the whole unindexed tail (measured at 1B relational: 3.3
        // refused builds and 3,873 tail records per scan call, and no sealed
        // set ever reached the full coverage MergedOrder requires).
        const auto merge_suffix = [&](size_t first) -> bool {
            const size_t n = next->runs.size();
            size_t total = 0;
            for (size_t i = first; i < n; ++i) total += next->runs[i].count;
            if (total >= order_merge_refused_entries_) return false;
            const size_t merge_bytes = 2 * total * sizeof(OrderEntry) +
                ((n - first + 1) / 2 + 1) * sizeof(size_t);
            if (!OrderIndexBytesFit(merge_bytes)) {
                order_merge_refused_entries_ = total;
                return false;
            }
            std::shared_ptr<OrderEntry[]> merged, scratch;
            try {
                merged = allocate_entries(total);
                scratch = allocate_entries(total);
            } catch (const std::bad_alloc&) {
                // Concurrent record admission consumed the checked headroom.
                order_merge_refused_entries_ = total;
                return false;
            }
            OrderEntry* out = merged.get();
            OrderEntry* tmp = scratch.get();
            // Merge adjacent pairs, preserving the original temporal run order
            // for exact ties. Boundaries use only the actual source count and
            // are charged along with both arrays and every retained old view.
            std::vector<size_t, OrderAllocator<size_t>> bounds{OrderAllocator<size_t>(this)};
            bounds.reserve((n - first + 1) / 2 + 1);
            size_t offset = 0;
            for (size_t i = first; i < n; i += 2) {
                bounds.push_back(offset);
                const auto& a = next->runs[i];
                if (i + 1 < n) {
                    const auto& b = next->runs[i + 1];
                    std::merge(a.entries.get(), a.entries.get() + a.count,
                               b.entries.get(), b.entries.get() + b.count,
                               out + offset, less);
                    offset += a.count + b.count;
                } else {
                    std::copy(a.entries.get(), a.entries.get() + a.count, out + offset);
                    offset += a.count;
                }
            }
            bounds.push_back(total);
            size_t segments = bounds.size() - 1;
            while (segments > 1) {
                size_t output_segments = 0;
                for (size_t i = 0; i < segments; i += 2) {
                    const size_t begin = bounds[i];
                    const size_t middle = bounds[i + 1];
                    const size_t end = bounds[std::min(i + 2, segments)];
                    if (i + 1 < segments)
                        std::merge(out + begin, out + middle, out + middle,
                                   out + end, tmp + begin, less);
                    else std::copy(out + begin, out + end, tmp + begin);
                    bounds[output_segments++] = begin;
                }
                bounds[output_segments] = total;
                segments = output_segments;
                std::swap(out, tmp);
            }
            if (out != merged.get()) std::swap(merged, scratch);
            OrderRun run;
            run.entries = std::move(merged);
            run.count = static_cast<uint32_t>(total);
            run.first_index = next->runs[first].first_index;
            run.level = level_for(total);
            next->runs.resize(first);
            next->runs.push_back(std::move(run));
            return true;
        };
        const auto merge_tail = [&]() {
            for (;;) {
                const size_t n = next->runs.size();
                const uint8_t level = next->runs.back().level;
                size_t first = n - 1;
                // A builder can catch up on more data than its predecessor.
                // Collect the entire smaller suffix before copying any of it.
                while (first != 0 && next->runs[first - 1].level < level) --first;
                if (first != n - 1) {
                    if (!merge_suffix(first)) return;
                    continue;
                }
                // Ordered classes make this endpoint check sufficient for all
                // of the trailing fanout runs to have exactly the same class.
                if (n >= kOrderMergeFanout &&
                    next->runs[n - kOrderMergeFanout].level == level) {
                    if (!merge_suffix(n - kOrderMergeFanout)) return;
                    continue;
                }
                return;
            }
        };

        // The existing block limit bounds private sorting workspace. A final
        // piece contains only fresh published records, even when it is smaller
        // than that limit. It remains immutable and is shared by the next view;
        // there is no carry-prefix replacement or per-write ordered maintenance.
        for (size_t first = covered; first < published_records;) {
            const size_t count = std::min(kOrderBlockRecords, published_records - first);
            OrderRun run;
            run.entries = allocate_entries(count);
            for (size_t i = 0; i < count; ++i) run.entries[i] = EntryFor(first + i);
            std::sort(run.entries.get(), run.entries.get() + count, less);
            run.count = static_cast<uint32_t>(count);
            run.first_index = static_cast<uint32_t>(first);
            run.level = level_for(count);
            next->runs.push_back(std::move(run));
            merge_tail();
            first += count;
        }
        // A sealed/legacy small view may still consolidate once. Use the same
        // balanced kernel; allocation refusal keeps the previous complete view
        // and its readable tail without modifying any reader-owned array.
        if ((force || max_resident_bytes_ == 0) &&
            next->runs.size() > 1 && published_records <= kOrderConsolidateMax)
            merge_suffix(0);
        next->indexed_records = published_records;
        size_t bytes = 0;
        for (const OrderRun& r : next->runs) bytes += r.count * sizeof(OrderEntry);
        next->bytes = bytes;
        OrderIndexBuildCounter().fetch_add(1, std::memory_order_relaxed);
        std::atomic_store_explicit(
            &order_state_,
            std::shared_ptr<const OrderIndexState>(std::move(next)),
            std::memory_order_release);
        return std::atomic_load_explicit(&order_state_, std::memory_order_acquire);
    } catch (const std::bad_alloc&) {
        // Readers can use the old immutable index plus the unindexed tail.
        // A refused build releases all private charges and changes no record.
        return state;
    }
}

std::optional<size_t> Memtable::RangePreparationBytes(size_t count, size_t endpoints) {
    if (count == 0) return size_t{0};
    const auto index = RangeTombstoneIndex::RequiredBytes(count, endpoints);
    if (!index) return std::nullopt;
    // Live relative index + absolute flush index + temporary views/encoding.
    // Endpoints and descriptors are derived from the admitted batch, never
    // from future capacity or the number of covered point keys. The fixed
    // allowance covers the shared image/control owner and codec header.
    size_t bytes = 128;
    const auto add = [&](size_t n) {
        if (n > SIZE_MAX - bytes) return false;
        bytes += n;
        return true;
    };
    if (count > SIZE_MAX / (sizeof(RangeTombstoneView) + 18) ||
        !add(*index) || !add(*index) || !add(endpoints) ||
        !add(count * (sizeof(RangeTombstoneView) + 18))) return std::nullopt;
    return bytes;
}

size_t Memtable::RangePreparationBudget() const {
    std::shared_lock<std::shared_mutex> lock(rw_lock_);
    if (entries_ != 0 || !range_tombstones_.empty()) return 0;
    if (max_resident_bytes_ == 0) return max_memtable_size_;
    const size_t fixed = ResidentBytesLocked();
    return fixed < max_resident_bytes_ ? max_resident_bytes_ - fixed : 0;
}

Status Memtable::PrepareRangeTombstones(const RangeTombstoneViews& markers) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    if (entries_ != 0 || !range_tombstones_.empty())
        return Status::InvalidArgument("range preparation requires a private empty memtable");
    if (markers.empty()) return Status::OK();
    size_t endpoints = 0;
    for (const auto& marker : markers) {
        if (marker.begin.size() > SIZE_MAX - endpoints)
            return Status::InvalidArgument("range endpoint bytes overflow");
        endpoints += marker.begin.size();
        if (marker.end.size() > SIZE_MAX - endpoints)
            return Status::InvalidArgument("range endpoint bytes overflow");
        endpoints += marker.end.size();
    }
    const auto charge = RangePreparationBytes(markers.size(), endpoints);
    const size_t limit = max_resident_bytes_ ? max_resident_bytes_ : max_memtable_size_;
    const size_t fixed = max_resident_bytes_ ? ResidentBytesLocked() : 0;
    if (!charge || fixed > limit || *charge > limit - fixed)
        return Status::InvalidArgument("range batch exceeds its memtable memory budget");
    const auto status = RangeTombstoneIndex::Build(markers, *charge, &range_tombstones_);
    if (!status.ok()) return status;
    range_workspace_bytes_ = *charge - range_tombstones_.RequestedBytes();
    // Marker-only generations must rotate, flush and recover their clock.
    min_sequence_.store(range_tombstones_.MinSequence(), std::memory_order_relaxed);
    max_sequence_.store(range_tombstones_.MaxSequence(), std::memory_order_relaxed);
    total_on_disk_size_ += endpoints + markers.size() * 18;
    return Status::OK();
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
    m.order_index = order_index_bytes_->load(std::memory_order_relaxed);
    m.order_index_reservation =
        std::max(m.order_index, OrderIndexReserveBytes(rec_count_)) - m.order_index;
    m.range_tombstones = range_tombstones_.empty() ? 0 : range_tombstones_.RequestedBytes();
    m.range_workspace_reservation = range_workspace_bytes_;
    m.batch_append_state = sizeof(BatchAppendState);
    m.record_blocks = RecordAllocatedBytes();
    m.record_directory = rec_block_capacity_ * sizeof(std::atomic<MemSlot*>);
    m.negative_filter = nf_words_ * sizeof(std::atomic<uint64_t>);
    m.flush_snapshot_reservation = SnapshotCandidateCountLocked() * sizeof(MemtableRecord);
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
    return std::make_pair(sequence_base_ + lo,
                          sequence_base_ + max_sequence_.load(std::memory_order_relaxed));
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
    // are no concurrent users here. Count the retirement before any memory
    // can be recycled (see Retirements).
    RetirementCounter().fetch_add(1, std::memory_order_acq_rel);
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

std::shared_ptr<const MemtableSet::MergedOrderIndex> MemtableSet::MergedOrder(bool allow_build) {
    auto cur = std::atomic_load_explicit(&merged_order_, std::memory_order_acquire);
    if (cur || !allow_build) return cur;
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
        return x.mt->Sequence(*ra) < y.mt->Sequence(*rb);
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
