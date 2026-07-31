#include "memtable.h"
#include <chrono>
#include "varint.h"
#include <algorithm>
#include <cstring>

namespace axiom {

Memtable::Memtable(size_t max_size) : max_memtable_size_(max_size) {
    // Modest floor only: pre-sizing for the full expected count charged
    // ~20 MB per memtable to EMPTY tables (the fresh active set alone held
    // ~77 MB at rest — measured). SwissTable growth is a cheap linear move
    // per doubling (unlike the old node-based unordered_map rehash), so the
    // handful of doublings on the way up cost the writer ~nothing.
    // CAUSAL PROBE (AXIOM_MT_RESERVE=1, default OFF). The comment above is right
    // that a SwissTable doubling is cheap FOR THE WRITER -- and it accounted only
    // for the writer. The move runs while holding rw_lock_ EXCLUSIVELY, so every
    // reader probing this shard blocks for its whole duration. Measured 2026-07-31
    // (bench/results/memseg3_churn.log, per-window gseg):
    //   memtable-probe prefix = 23.4us per MILLION puts/s, linear across 5 windows
    //     (47.1us at 1.99M puts/s ... 9.3us at 0.41M), spread <6%
    //   mtlock blocked-time tracks it exactly: 1.32 -> 0.99 -> 0.58 -> 0.39 -> 0.02 thr
    //   max prefix 105,534us -- one Get blocked 105ms, the shape of an O(n) rehash
    //   Gets: ~100k/s quiesced (device gives 98k IOPS) vs 42-56k/s under write load
    // So pre-sizing eliminates the rehash and should collapse `mem` toward zero. It
    // costs the ~20 MB/memtable the note above rejects, which is why this is a PROBE
    // and not the fix: if it confirms causality, the real change is to rebuild the
    // table outside the reader-visible lock and publish it by RCU (as TRLMap does),
    // which costs only a transient 2x during the rebuild instead of standing memory.
    static const size_t reserve_n = [] {
        const char* e = std::getenv("AXIOM_MT_RESERVE");
        return (e && e[0] == '1') ? size_t(0) : size_t(1u << 14);
    }();
    // 32 B/entry is a conservative floor for on-disk entry size, so this bounds the
    // count the byte budget can admit; if entries are smaller we take a doubling or
    // two rather than none, still far fewer than growing from 16k.
    table_.reserve(reserve_n ? reserve_n : (max_size / 32));
    NfInit(max_size);
}

Memtable::~Memtable() {
}

void Memtable::Reset(size_t max_size) {
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    table_.clear();  // keeps backing capacity — the point of recycling
    arena_.ReleaseSlabs();
    total_on_disk_size_ = 0;
    max_memtable_size_ = max_size;
    NfInit(max_size);   // safe: holding rw_lock_ exclusively and the table is empty
}

void Memtable::Put(const uint8_t* key, size_t key_len,
                   const uint8_t* value, size_t value_len,
                   uint64_t sequence_number) {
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

    auto it = table_.find(probe);
    if (it != table_.end()) {
        // Update: copy only the new value into the arena; the old value bytes
        // stay dead in the arena until the memtable flushes (bounded by the
        // arena-size fullness check below).
        const size_t old_entry_size =
            VarintSize(it->first.len) + it->first.len +
            VarintSize(it->second.value_len) + it->second.value_len;
        it->second.value = arena_.Copy(value, value_len);
        it->second.value_len = static_cast<uint32_t>(value_len);
        it->second.sequence_number = sequence_number;
        total_on_disk_size_ = total_on_disk_size_ - old_entry_size + new_entry_size;
    } else {
        // New entry: one arena copy for key+value, one flat-map insert. The
        // probe span points at the caller's buffer; the stored key must point
        // at the arena copy.
        MemSpan stored_key{arena_.Copy(key, key_len), static_cast<uint32_t>(key_len)};
        MemtableEntryRef ref;
        ref.value = arena_.Copy(value, value_len);
        ref.value_len = static_cast<uint32_t>(value_len);
        ref.sequence_number = sequence_number;
        table_.emplace(stored_key, ref);
        total_on_disk_size_ += new_entry_size;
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

    // Shared lock: a concurrent Put may rehash the table.
#if AXIOM_INSTRUMENT
    CounterBlock& ctr = MyCounters();
    ++ctr.sh_acq;
#endif
    std::shared_lock<std::shared_mutex> lock(rw_lock_, std::try_to_lock);
    if (!lock.owns_lock()) {
#if AXIOM_INSTRUMENT
        ++ctr.sh_contend;
#endif
        lock.lock();
    }

    auto it = table_.find(probe);
    if (it == table_.end()) {
        return false;
    }
    value_out.assign(it->second.value, it->second.value + it->second.value_len);
    return true;
}

std::vector<MemtableRecord> Memtable::SnapshotSorted() const {
    std::vector<MemtableRecord> records;
    {
        std::shared_lock<std::shared_mutex> lock(rw_lock_);
        records.reserve(table_.size());
        for (const auto& kv : table_) {
            MemtableRecord r;
            r.key = kv.first;
            r.value = MemSpan{kv.second.value, kv.second.value_len};
            r.sequence_number = kv.second.sequence_number;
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

bool Memtable::IsFull() const {
    // Fullness is the larger of the on-disk estimate and actual arena usage:
    // under same-key update churn the arena accumulates dead value versions
    // that the on-disk estimate (which replaces sizes) does not see, and the
    // memtable's real memory footprint must stay bounded regardless.
    const size_t footprint =
        total_on_disk_size_ > arena_.Used() ? total_on_disk_size_ : arena_.Used();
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
