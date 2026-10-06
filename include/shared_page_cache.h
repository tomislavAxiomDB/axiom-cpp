#pragma once

#include "memtable_budget.h"
#include "page_cache.h"

#include <array>
#include <cerrno>
#include <limits>
#include <new>
#include <system_error>
#include <sys/mman.h>
#include <unistd.h>

namespace axiom {

// A cache loan owns complete slabs: payload AND fixed indexing metadata. Slabs
// have four-way CLOCK sets; there are no heap nodes per cached page. The fixed
// 64-shard control object is reported separately, like the fixed cache's own
// bookkeeping. Reserved virtual address space is not committed cache capacity.
//
// All reads copy under one shard mutex, then release it BEFORE disk I/O. Resize
// serializes only maintenance/reclaimers, not readers. Reclaim hides one slab,
// drops its physical pages with MADV_DONTNEED, THEN returns its budget charge.
// No writer admission depends on a flush, RCU grace period, or I/O to reclaim.
class ElasticPageCache final : public MemtableBudgetController::ReclaimableCache {
public:
    using Key = PageCache::Key;
    static constexpr size_t kShards = 64;
    static constexpr size_t kPage = 4096;
    static constexpr size_t kSlots = 256;
    static constexpr size_t kWays = 4;
    static constexpr size_t kGroups = kSlots / kWays;
private:
    struct Slot { Key key; uint8_t valid = 0; uint8_t ref = 0; };
    struct Metadata {
        std::array<Slot, kSlots> slots{};
        std::array<uint8_t, kGroups> hands{};
        size_t resident = 0;
    };
public:
    static constexpr size_t kMetadataBytes =
        (sizeof(Metadata) + kPage - 1) / kPage * kPage;
    static constexpr size_t kSlabBytes = kMetadataBytes + kSlots * kPage;

    struct Stats {
        size_t charged_bytes = 0, peak_bytes = 0, resident = 0, slots = 0;
        uint64_t hits = 0, misses = 0, inserts = 0, evictions = 0, drops = 0;
        uint64_t grows = 0, shrinks = 0;
    };

    static std::shared_ptr<ElasticPageCache> Create(MemtableBudgetController& budget) {
        auto cache = std::shared_ptr<ElasticPageCache>(
            new ElasticPageCache(budget.GetSnapshot().memtable_limit_bytes));
        cache->loan_ = budget.AttachCache(cache);
        return cache;
    }
    ~ElasticPageCache() override {
        // No users remain (admission takes a strong reference before callback).
        // Unmap before the loan member's destructor returns its whole charge.
        for (auto& s : shards_) {
            if (s.base && ::munmap(s.base, shard_mapping_bytes_) != 0)
                std::terminate();
        }
    }

    bool Lookup(const Key& key, void* dst) {
        const size_t hash = PageCache::KeyHash{}(key);
        auto& s = shards_[hash % kShards];
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.slabs) {
            uint8_t* slab = Slab(s, BankOf(hash >> 12, s.slabs));
            auto& m = *reinterpret_cast<Metadata*>(slab);
            const size_t first = ((hash >> 6) % kGroups) * kWays;
            for (size_t i = first; i < first + kWays; ++i) {
                auto& slot = m.slots[i];
                if (slot.valid && slot.key == key) {
                    slot.ref = 1;
                    std::memcpy(dst, slab + kMetadataBytes + i * kPage, kPage);
                    ++s.stats.hits;
                    return true;
                }
            }
        }
        ++s.stats.misses;
        return false;
    }
    void Insert(const Key& key, const void* src) {
        const size_t hash = PageCache::KeyHash{}(key);
        auto& s = shards_[hash % kShards];
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.slabs) return;
        uint8_t* slab = Slab(s, BankOf(hash >> 12, s.slabs));
        auto& m = *reinterpret_cast<Metadata*>(slab);
        const size_t group = (hash >> 6) % kGroups;
        const size_t first = group * kWays;
        size_t victim = kSlots;
        for (size_t i = first; i < first + kWays; ++i) {
            if (m.slots[i].valid && m.slots[i].key == key) return;
            if (!m.slots[i].valid) victim = i;
        }
        if (victim == kSlots) {
            auto& hand = m.hands[group];
            while (m.slots[first + hand].ref) {
                m.slots[first + hand].ref = 0;
                hand = (hand + 1) % kWays;
            }
            victim = first + hand;
            hand = (hand + 1) % kWays;
            ++s.stats.evictions;
        } else {
            ++m.resident;
            ++s.stats.resident;
        }
        auto& slot = m.slots[victim];
        slot.key = key;
        slot.valid = slot.ref = 1;
        std::memcpy(slab + kMetadataBytes + victim * kPage, src, kPage);
        ++s.stats.inserts;
    }
    void DropFile(uint64_t incarnation, uint64_t sstable) {
        DropIncarnation(incarnation, sstable);
    }
    void DropIncarnation(uint64_t incarnation, std::optional<uint64_t> sstable = std::nullopt) {
        for (auto& s : shards_) {
            std::lock_guard<std::mutex> lock(s.mutex);
            for (size_t b = 0; b < s.slabs; ++b) {
                auto& m = *reinterpret_cast<Metadata*>(Slab(s, b));
                for (auto& slot : m.slots) {
                    if (slot.valid && slot.key.incarnation == incarnation &&
                        (!sstable || slot.key.sstable_id == *sstable)) {
                        slot.valid = slot.ref = 0;
                        --m.resident;
                        --s.stats.resident;
                        ++s.stats.drops;
                    }
                }
            }
        }
    }

    void SetTarget(size_t bytes, size_t write_headroom) {
        std::lock_guard<std::mutex> resize(resize_mutex_);
        const size_t target = bytes / kSlabBytes;
        ShrinkLocked(target);
        while (slabs_ < target) {
            auto& s = shards_[slabs_ % kShards];
            if (s.slabs == slabs_per_shard_ ||
                !loan_.TryGrow(kSlabBytes, write_headroom)) break;
            // Readers cannot address this suffix until publication. No page
            // payload is touched just to claim capacity; demand fills it.
            new (Slab(s, s.slabs)) Metadata{};
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                ++s.slabs;
            }
            ++slabs_;
            ++grows_;
            peak_bytes_ = std::max(peak_bytes_, loan_.bytes());
        }
    }
    void Reclaim(size_t bytes) override {
        std::lock_guard<std::mutex> resize(resize_mutex_);
        const size_t count = bytes / kSlabBytes + (bytes % kSlabBytes != 0);
        ShrinkLocked(slabs_ - std::min(slabs_, count));
    }
    Stats GetStats() const {
        // Maintenance owns resize -> shard -> budget, never the reverse.
        std::lock_guard<std::mutex> resize(resize_mutex_);
        Stats out;
        out.charged_bytes = loan_.bytes();
        out.peak_bytes = peak_bytes_;
        out.slots = slabs_ * kSlots;
        out.grows = grows_; out.shrinks = shrinks_;
        for (const auto& s : shards_) {
            std::lock_guard<std::mutex> lock(s.mutex);
            out.resident += s.stats.resident;
            out.hits += s.stats.hits; out.misses += s.stats.misses;
            out.inserts += s.stats.inserts; out.evictions += s.stats.evictions;
            out.drops += s.stats.drops;
        }
        return out;
    }
private:
    friend struct SharedPageCacheTestPeer;
    struct Shard {
        mutable std::mutex mutex;
        uint8_t* base = nullptr;
        size_t slabs = 0;
        Stats stats;
    };
    explicit ElasticPageCache(size_t limit) {
        const long system_page = ::sysconf(_SC_PAGESIZE);
        if (system_page != static_cast<long>(kPage))
            throw std::invalid_argument("elastic page cache requires 4 KiB system pages");
        const size_t max_slabs = limit / kSlabBytes;
        slabs_per_shard_ = max_slabs / kShards + (max_slabs % kShards != 0);
        shard_mapping_bytes_ = slabs_per_shard_ * kSlabBytes;
        if (!shard_mapping_bytes_) return;
        try {
            for (auto& s : shards_) {
                void* address = ::mmap(nullptr, shard_mapping_bytes_,
                    PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (address == MAP_FAILED)
                    throw std::system_error(errno, std::generic_category(), "elastic cache mmap");
                s.base = static_cast<uint8_t*>(address);
                // Avoid THP committing/reclaiming outside slab boundaries.
                if (::madvise(s.base, shard_mapping_bytes_, MADV_NOHUGEPAGE) != 0)
                    throw std::system_error(errno, std::generic_category(), "elastic cache no-THP");
            }
        } catch (...) {
            for (auto& s : shards_) if (s.base) ::munmap(s.base, shard_mapping_bytes_);
            throw;
        }
    }
    static uint8_t* Slab(const Shard& s, size_t index) {
        return s.base + index * kSlabBytes;
    }
    static size_t BankOf(size_t hash, size_t count) {
        // Linear hashing: adding one bank only splits one existing bank, not
        // all cache mappings as hash % count would. No forwarding search.
        const size_t base = size_t{1} << (63 - __builtin_clzll(count));
        size_t index = hash & (2 * base - 1);
        return index < count ? index : index - base;
    }
    void ShrinkLocked(size_t target) {
        while (slabs_ > target) {
            auto& s = shards_[(slabs_ - 1) % kShards];
            uint8_t* slab;
            size_t resident;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                slab = Slab(s, s.slabs - 1);
                resident = reinterpret_cast<Metadata*>(slab)->resident;
                --s.slabs;  // all copies from this slab have now completed
                s.stats.resident -= resident;
                s.stats.evictions += resident;
            }
            if (::madvise(slab, kSlabBytes, MADV_DONTNEED) != 0) {
                // A failed advisory syscall may have partially discarded
                // pages. Keep the entire charge, but invalidate ALL keys before
                // republishing this slab; otherwise an old valid key could
                // serve zeroed payload. Admission can retry reclamation later.
                const int error = errno;
                new (slab) Metadata{};
                std::lock_guard<std::mutex> lock(s.mutex);
                ++s.slabs;
                throw std::system_error(error, std::generic_category(), "elastic cache reclaim");
            }
            --slabs_;
            ++shrinks_;
            loan_.Release(kSlabBytes);
        }
    }
    MemtableBudgetController::CacheReservation loan_;
    mutable std::mutex resize_mutex_;
    std::array<Shard, kShards> shards_;
    size_t slabs_per_shard_ = 0, shard_mapping_bytes_ = 0, slabs_ = 0;
    size_t peak_bytes_ = 0;
    uint64_t grows_ = 0, shrinks_ = 0;
};

// Preserve the established fixed-cache behavior when borrowing is disabled.
// The floor owns its own allocation, never participates in pipeline reclaim,
// and remains replaceable cache capacity (not permanently pinned pages).
class SharedPageCache {
public:
    explicit SharedPageCache(size_t floor_bytes) : floor_(floor_bytes) {}
    void EnableBorrowing(MemtableBudgetController& budget) {
        const auto floor = floor_.GetStats();
        const size_t pages = floor.budget_bytes / 4096;
        const size_t shards = std::min<size_t>(pages, 64);
        const size_t expected_slots = shards ? pages / shards * shards : 0;
        if (floor.slots != expected_slots)
            throw std::bad_alloc();  // cannot silently weaken the promised floor
        elastic_ = ElasticPageCache::Create(budget);
    }
    bool enabled() const { return floor_.enabled() || elastic_ != nullptr; }
    bool Lookup(const PageCache::Key& key, void* dst) {
        return floor_.Lookup(key, dst) || (elastic_ && elastic_->Lookup(key, dst));
    }
    void Insert(const PageCache::Key& key, const void* src) {
        floor_.Insert(key, src);
        if (elastic_) elastic_->Insert(key, src);
    }
    void DropIncarnation(uint64_t incarnation) {
        floor_.DropIncarnation(incarnation);
        if (elastic_) elastic_->DropIncarnation(incarnation);
    }
    void DropFile(uint64_t incarnation, uint64_t sstable) {
        floor_.DropFile(incarnation, sstable);
        if (elastic_) elastic_->DropFile(incarnation, sstable);
    }
    void SetElasticTarget(size_t bytes, size_t headroom) {
        if (elastic_) elastic_->SetTarget(bytes, headroom);
    }
    PageCache::Stats GetStats() const {
        auto s = floor_.GetStats();
        s.floor_bytes = s.budget_bytes;
        if (!elastic_) return s;
        const auto e = elastic_->GetStats();
        s.elastic_bytes = e.charged_bytes;
        s.elastic_peak_bytes = e.peak_bytes;
        s.elastic_control_bytes = sizeof(ElasticPageCache);
        s.elastic_grows = e.grows; s.elastic_shrinks = e.shrinks;
        s.budget_bytes += e.charged_bytes;
        s.slots += e.slots; s.resident += e.resident;
        s.hits += e.hits;
        s.misses = floor_.enabled() ? (s.misses > e.hits ? s.misses - e.hits : 0) : e.misses;
        s.inserts += e.inserts; s.evictions += e.evictions; s.drops += e.drops;
        return s;
    }
private:
    PageCache floor_;
    std::shared_ptr<ElasticPageCache> elastic_;
};

}  // namespace axiom
