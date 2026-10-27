#pragma once
// PageCache: a fixed-budget, sharded, CLOCK-evicted cache of 4 KiB SSTable
// pages for the Get and Scan read paths.
//
// WHY IT EXISTS (2026-09-05). At 1B records Workload E pins the device at its
// IOPS ceiling (600K reads/s) for every engine that caches no data; the
// comparison engines that do cache (SplinterDB's buffer pool) serve YCSB's
// zipfian hot start keys from memory and were measured reading 5.6 pages per
// scan against 9.6 with uniform starts. This cache exists so Axiom can be
// compared at equal memory WITH data caching as well as without. It is OFF by
// default (DatabaseConfig::page_cache_bytes == 0) and every result line that
// uses it says so.
//
// IDENTITY. A page is keyed by (bucket fd-cache incarnation, sstable id, page
// offset within the sstable): exactly the file identity the FdCache uses plus
// the offset. Paths and page POSITIONS are not identities (eager-supersession
// republications shift positions; bucket numbers are reused), but a sealed
// sstable's bytes at a given offset never change for the life of its
// incarnation, so a hit can never serve another file's bytes. A new physical
// run always gets a new incarnation and an incarnation is never reissued, so
// pages of unlinked files and retired runs cannot alias. Database therefore
// does not drop them: nothing references them again, so the CLOCK hand clears
// their bit on its first pass and reuses the slot on its second. (Dropping them
// eagerly walked every resident page under each shard lock once per unlinked
// SST, ~700 times in 220 s of 5B YCSB A. Each walk took ~100 ms at a 4 GiB
// floor and grows with residency; at a 68 GiB floor readers waited 3.6-11 ms
// per shard lock and A fell from 1.80M to 0.67M ops/s. Measured 2026-10-26.)
//
// MEMORY. Up to budget / page_bytes slots, allocated once per shard (page-aligned,
// touched lazily so RSS grows only as the cache fills), plus slot/map/shard
// bookkeeping. Budgets smaller than one page stay disabled. Smaller caches use
// fewer shards; at 64+ pages the established 64-shard capacity rounding remains
// unchanged. Nothing here scales with item count; the bound is the config.
//
// CONCURRENCY. Copy in, copy out under a per-shard mutex (up to 64 shards). A 4 KiB
// memcpy under the lock is ~300 ns; at 600K pages/s that is <0.3 core. Copying
// keeps cursor buffers (O_DIRECT slabs) independent of eviction, so no pins,
// no hazard pointers, no lifetime coupling with readers. The shard count and
// backing allocations are immutable after construction; no shared resize lock.
//
// EVICTION. CLOCK with one reference bit per slot: hits set it, the hand clears
// it on the first pass and evicts on the second. Insert of a key already
// present is a no-op (the resident copy is by construction identical).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <optional>

namespace axiom {

class PageCache {
public:
    struct Key {
        uint64_t incarnation = 0;
        uint64_t sstable_id = 0;
        uint64_t page = 0;   // offset within the sstable, in pages
        bool operator==(const Key& o) const {
            return incarnation == o.incarnation && sstable_id == o.sstable_id &&
                   page == o.page;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            uint64_t x = k.incarnation * 0x9E3779B97F4A7C15ull;
            x ^= (k.sstable_id + 0x632BE59BD9B4E019ull) * 0xBF58476D1CE4E5B9ull;
            x ^= x >> 29;
            x += k.page * 0x94D049BB133111EBull;
            x ^= x >> 32;
            x *= 0xD6E8FEB86659FD93ull;
            x ^= x >> 32;
            return static_cast<size_t>(x);
        }
    };
    struct Stats {
        uint64_t budget_bytes = 0;
        uint64_t slots = 0;
        uint64_t resident = 0;    // slots currently holding a page
        uint64_t hits = 0;
        uint64_t misses = 0;      // lookups that found nothing
        uint64_t inserts = 0;
        uint64_t evictions = 0;
        uint64_t drops = 0;       // pages removed by DropIncarnation
        uint64_t floor_bytes = 0;
        uint64_t elastic_bytes = 0;
        uint64_t elastic_peak_bytes = 0;
        uint64_t elastic_control_bytes = 0;
        uint64_t elastic_grows = 0;
        uint64_t elastic_shrinks = 0;
        uint64_t target_bytes = 0;
        uint64_t write_headroom_bytes = 0;
        uint64_t fill_bytes_per_sec = 0;
        uint64_t drain_bytes_per_sec = 0;
    };

    PageCache(size_t budget_bytes, size_t page_bytes = 4096)
        : page_bytes_(page_bytes), budget_bytes_(budget_bytes) {
        if (page_bytes == 0) return;
        const size_t total_slots = budget_bytes / page_bytes;
        shard_count_ = std::min(total_slots, kShards);
        if (shard_count_ == 0) return;
        shards_ = std::make_unique<Shard[]>(shard_count_);
        const size_t per_shard = total_slots / shard_count_;
        for (size_t i = 0; i < shard_count_; ++i) {
            auto& s = shards_[i];
            void* p = nullptr;
            if (::posix_memalign(&p, page_bytes_, per_shard * page_bytes_) != 0) {
                // Leave earlier shards allocated; mark this one empty. The cache
                // simply holds fewer pages.
                continue;
            }
            s.base = static_cast<uint8_t*>(p);
            s.slots.resize(per_shard);
            // A one-page shard already has its complete index in the slot.
            // Avoid allocating/freeing a hash node on every replacement.
            if (per_shard > 1) s.map.reserve(per_shard + per_shard / 4);
            slots_ += per_shard;
        }
        enabled_ = slots_ > 0;
    }
    ~PageCache() = default;
    PageCache(const PageCache&) = delete;
    PageCache& operator=(const PageCache&) = delete;

    bool enabled() const { return enabled_; }

    // Copies the page into dst (page_bytes) and returns true on a hit.
    bool Lookup(const Key& key, void* dst) {
        if (!enabled_) return false;
        const size_t hash = KeyHash{}(key);
        Shard& s = shards_[ShardOf(hash)];
        // The sole resident's fingerprint is published after its protected
        // copy. A mismatch proves a miss at this load; a match still requires
        // the lock and full identity check (hash collisions never serve data).
        // Concurrent insert/drop may change residency after this linearization.
        if (s.slots.size() == 1 &&
            s.resident_hash.load(std::memory_order_acquire) != hash) {
            misses_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        bool hit = false;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            if (s.slots.size() == 1) {
                Slot& slot = s.slots.front();
                if (slot.occupied && slot.key == key) {
                    slot.ref = 1;
                    std::memcpy(dst, s.base, page_bytes_);
                    hit = true;
                }
            } else {
                auto it = s.map.find(key);
                if (it != s.map.end()) {
                    s.slots[it->second].ref = 1;
                    std::memcpy(dst, s.base + static_cast<size_t>(it->second) * page_bytes_,
                                page_bytes_);
                    hit = true;
                }
            }
        }
        // Updating shared statistics must not extend the protected page copy.
        (hit ? hits_ : misses_).fetch_add(1, std::memory_order_relaxed);
        return hit;
    }

    // Copies src (page_bytes) into the cache under key, evicting by CLOCK.
    void Insert(const Key& key, const void* src) {
        if (!enabled_) return;
        const size_t hash = KeyHash{}(key);
        Shard& s = shards_[ShardOf(hash)];
        bool evicted = false;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            if (s.slots.empty()) return;
            if (s.slots.size() == 1) {
                Slot& slot = s.slots.front();
                if (slot.occupied && slot.key == key) return;
                // CLOCK's only candidate gets its second chance and is then
                // replaced. Preserve the existing high-water eviction count,
                // including refills after retirement cleared that candidate.
                evicted = s.filled != 0;
                s.filled = 1;
                slot.key = key;
                slot.ref = 1;
                slot.occupied = true;
                std::memcpy(s.base, src, page_bytes_);
                s.resident_hash.store(hash, std::memory_order_release);
            } else {
                if (s.map.find(key) != s.map.end()) return;
                uint32_t victim;
                if (s.filled < s.slots.size()) {
                    victim = static_cast<uint32_t>(s.filled++);
                } else {
                    // Second-chance sweep: at most two passes find a slot.
                    for (;;) {
                        Slot& cand = s.slots[s.hand];
                        if (cand.ref) {
                            cand.ref = 0;
                            s.hand = (s.hand + 1) % static_cast<uint32_t>(s.slots.size());
                            continue;
                        }
                        victim = s.hand;
                        s.hand = (s.hand + 1) % static_cast<uint32_t>(s.slots.size());
                        break;
                    }
                    s.map.erase(s.slots[victim].key);
                    evicted = true;
                }
                Slot& slot = s.slots[victim];
                slot.key = key;
                slot.ref = 1;
                slot.occupied = true;
                std::memcpy(s.base + static_cast<size_t>(victim) * page_bytes_, src,
                            page_bytes_);
                s.map.emplace(key, victim);
            }
        }
        if (evicted) evictions_.fetch_add(1, std::memory_order_relaxed);
        inserts_.fetch_add(1, std::memory_order_relaxed);
    }

    // Removes every page of an incarnation (or one of its files). O(resident)
    // under the shard locks, so Database does not call it on retirement (see
    // IDENTITY above); dead pages age out under CLOCK instead.
    void DropFile(uint64_t incarnation, uint64_t sstable) {
        DropIncarnation(incarnation, sstable);
    }
    void DropIncarnation(uint64_t incarnation, std::optional<uint64_t> sstable = std::nullopt) {
        if (!enabled_) return;
        uint64_t dropped = 0;
        for (size_t i = 0; i < shard_count_; ++i) {
            auto& s = shards_[i];
            std::lock_guard<std::mutex> lk(s.mu);
            if (s.slots.size() == 1) {
                Slot& slot = s.slots.front();
                if (slot.occupied && slot.key.incarnation == incarnation &&
                    (!sstable || slot.key.sstable_id == *sstable)) {
                    slot.key = Key{};
                    slot.ref = 0;
                    slot.occupied = false;
                    s.resident_hash.store(0, std::memory_order_release);
                    ++dropped;
                }
                continue;
            }
            for (auto it = s.map.begin(); it != s.map.end();) {
                if (it->first.incarnation == incarnation &&
                    (!sstable || it->first.sstable_id == *sstable)) {
                    // Leave the slot's bytes; mark it free by giving it a key
                    // that can never be looked up (incarnation 0 is reserved)
                    // and clearing its reference so the hand takes it first.
                    Slot& slot = s.slots[it->second];
                    slot.key = Key{};
                    slot.ref = 0;
                    slot.occupied = false;
                    it = s.map.erase(it);
                    ++dropped;
                } else {
                    ++it;
                }
            }
        }
        drops_.fetch_add(dropped, std::memory_order_relaxed);
    }

    Stats GetStats() const {
        Stats st;
        st.budget_bytes = budget_bytes_;
        st.slots = slots_;
        for (size_t i = 0; i < shard_count_; ++i) {
            const auto& s = shards_[i];
            std::lock_guard<std::mutex> lk(s.mu);
            st.resident += s.slots.size() == 1 ? s.slots.front().occupied : s.map.size();
        }
        st.hits = hits_.load(std::memory_order_relaxed);
        st.misses = misses_.load(std::memory_order_relaxed);
        st.inserts = inserts_.load(std::memory_order_relaxed);
        st.evictions = evictions_.load(std::memory_order_relaxed);
        st.drops = drops_.load(std::memory_order_relaxed);
        return st;
    }

private:
    friend struct PageCacheTestPeer;
    static constexpr size_t kShards = 64;
    struct Slot {
        Key key;
        uint8_t ref = 0;
        bool occupied = false;
    };
    static_assert(sizeof(Slot) == sizeof(Key) + alignof(Key),
                  "occupancy must use existing slot padding");
    struct Shard {
        mutable std::mutex mu;
        std::unordered_map<Key, uint32_t, KeyHash> map;
        std::vector<Slot> slots;
        uint8_t* base = nullptr;
        size_t filled = 0;     // slots handed out before the first eviction
        uint32_t hand = 0;
        std::atomic<size_t> resident_hash{0};  // one-slot miss hint, never hit identity
        // Own the slab even if a later allocation throws during construction.
        ~Shard() { std::free(base); }
    };
    size_t ShardOf(size_t hash) const {
        // Retain both the mapping and constant-modulus fast path for existing
        // cache sizes. Tiny caches address only their allocated shards.
        return shard_count_ == kShards ? hash % kShards : hash % shard_count_;
    }

    const size_t page_bytes_;
    const size_t budget_bytes_;
    size_t slots_ = 0;
    bool enabled_ = false;
    size_t shard_count_ = 0;
    std::unique_ptr<Shard[]> shards_;
    std::atomic<uint64_t> hits_{0}, misses_{0}, inserts_{0}, evictions_{0}, drops_{0};
};

}  // namespace axiom
