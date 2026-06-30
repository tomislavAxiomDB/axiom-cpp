#include "pool_allocator.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <unistd.h>

#include <sys/mman.h>
#include <urcu.h>
#include <urcu/rculist.h>

namespace axiom {

namespace {

/// Foreground `mmap` retries for new slabs; then exit — sustained `ENOMEM` is treated as fatal.
constexpr int kMmapRetryMaxAttempts = 8;
constexpr int kExitCodeMmapRetriesExhausted = 87;
constexpr int kExitCodeSlabPublishFailed = 88;

struct RcuThreadRegistration {
    RcuThreadRegistration() { rcu_register_thread(); }
    ~RcuThreadRegistration() { rcu_unregister_thread(); }
};

inline void ensureRcuThreadRegistered() {
    thread_local RcuThreadRegistration reg;
    (void)reg;
}

}  // namespace

Slab::Slab(std::uint8_t* d, std::size_t n) : data(d), map_bytes(n) {}

Slab::Slab(Slab&& o) noexcept : data(o.data), map_bytes(o.map_bytes) {
    o.data = nullptr;
    o.map_bytes = 0;
}

Slab& Slab::operator=(Slab&& o) noexcept {
    if (this != &o) {
        reset();
        data = o.data;
        map_bytes = o.map_bytes;
        o.data = nullptr;
        o.map_bytes = 0;
    }
    return *this;
}

Slab::~Slab() { reset(); }

void Slab::unmap() noexcept {
    if (data != nullptr && map_bytes != 0) {
        ::munmap(data, map_bytes);
    }
}

void Slab::reset() noexcept {
    unmap();
    data = nullptr;
    map_bytes = 0;
}

PoolAllocator::SlabNode::SlabNode(std::uint64_t slab_index_in, std::uint8_t* data, std::size_t slab_bytes,
                                  std::uint32_t slots_per_slab)
    : slab_index(slab_index_in),
      slab(std::make_unique<Slab>(data, slab_bytes)),
      rev_slots(static_cast<std::size_t>(slots_per_slab), kNull),
      slot_locks(static_cast<std::size_t>(slots_per_slab)) {
    CDS_INIT_LIST_HEAD(&link);
    for (auto& lk : slot_locks) {
        lk.store(0, std::memory_order_relaxed);
    }
}

PoolAllocator::PoolAllocator(std::size_t max_handles, std::size_t min_slab_bytes,
                             std::size_t max_slab_bytes)
    : max_handles_(max_handles) {
    long ps = ::sysconf(_SC_PAGESIZE);
    page_size_ = (ps > 0) ? static_cast<std::size_t>(ps) : std::size_t{4096};

    if (min_slab_bytes == 0) {
        min_slab_bytes = page_size_;
    }
    if (max_slab_bytes == 0) {
        max_slab_bytes = std::min<std::size_t>(65536, PoolHandleWord::kMaxSlabSpanBytes);
    }

    initSlabPolicy(min_slab_bytes, max_slab_bytes);
}

void PoolAllocator::initSlabPolicy(std::size_t min_slab_bytes, std::size_t max_slab_bytes) {
    const std::size_t ps = page_size_;
    if (min_slab_bytes % ps != 0 || max_slab_bytes % ps != 0) {
        throw std::invalid_argument(
            "PoolAllocator: min_slab_bytes and max_slab_bytes must be multiples of page_size");
    }
    if (min_slab_bytes == 0 || max_slab_bytes < min_slab_bytes) {
        throw std::invalid_argument("PoolAllocator: invalid slab byte range");
    }

    const std::uint32_t min_pages = static_cast<std::uint32_t>(min_slab_bytes / ps);
    const std::uint32_t max_pages = static_cast<std::uint32_t>(max_slab_bytes / ps);
    if (max_pages < min_pages) {
        throw std::invalid_argument("PoolAllocator: max_slab_bytes < min_slab_bytes after rounding");
    }

    for (std::size_t c = 0; c < kNumSizeClasses; ++c) {
        const std::uint32_t ci = static_cast<std::uint32_t>(c);
        SizeClass& sc = size_class_table_[c];
        CDS_INIT_LIST_HEAD(&sc.slabs_head);
        sc.slab_base_index.store(0, std::memory_order_relaxed);
        sc.slab_max_index.store(0, std::memory_order_relaxed);
        const std::size_t B = PoolHandleWord::block_size_for_class(ci);
        sc.block_size = B;

        if (B == 0) {
            sc.pages_per_slab = 0;
            sc.blocks_per_slab = 0;
            sc.slab_bytes = 0;
            continue;
        }

        // Smallest slab size that is both a whole page mmap and a whole number of `B`-byte blocks.
        const std::size_t period = (ps / std::gcd(ps, B)) * B;
        const std::size_t k_min = (min_slab_bytes + period - 1u) / period;
        const std::size_t k_max = max_slab_bytes / period;

        std::uint32_t best_pages = 0;
        std::uint32_t best_blocks = 0;

        if (k_min <= k_max && k_max != 0) {
            const std::size_t slab_bytes = k_min * period;
            best_pages = static_cast<std::uint32_t>(slab_bytes / ps);
            best_blocks = static_cast<std::uint32_t>(slab_bytes / B);
            sc.pages_per_slab = best_pages;
            sc.blocks_per_slab = best_blocks;
            sc.slab_bytes = slab_bytes;
            continue;
        }

        std::size_t best_waste = std::numeric_limits<std::size_t>::max();
        for (std::uint32_t np = min_pages; np <= max_pages; ++np) {
            const std::size_t slab_bytes = static_cast<std::size_t>(np) * ps;
            const std::uint32_t blocks = static_cast<std::uint32_t>(slab_bytes / B);
            if (blocks == 0) {
                continue;
            }
            const std::size_t waste = slab_bytes - static_cast<std::size_t>(blocks) * B;
            if (waste < best_waste ||
                (waste == best_waste && blocks > best_blocks)) {
                best_waste = waste;
                best_pages = np;
                best_blocks = blocks;
            }
        }

        if (best_pages == 0) {
            best_pages = max_pages;
            const std::size_t slab_bytes = static_cast<std::size_t>(best_pages) * ps;
            best_blocks = static_cast<std::uint32_t>(slab_bytes / B);
        }

        sc.pages_per_slab = best_pages;
        sc.blocks_per_slab = best_blocks;
        sc.slab_bytes = static_cast<std::size_t>(best_pages) * ps;
    }
}

void PoolAllocator::lockHandleSpin(std::size_t idx) {
    std::uint8_t expected = 0;
    while (!handle_spins_[idx].compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
        expected = 0;
        int spin_count = 4;
        while (spin_count > 0 &&
               handle_spins_[idx].load(std::memory_order_relaxed) != 0) {
            --spin_count;
        }
        if (spin_count == 0) {
            std::this_thread::yield();
        }
    }
}

void PoolAllocator::unlockHandleSpin(std::size_t idx) {
    handle_spins_[idx].store(0, std::memory_order_release);
}

PoolAllocator::Handle PoolAllocator::newHandle() {
    std::lock_guard<std::mutex> lock(handles_mu_);
    if (!free_handles_.empty()) {
        const Handle h = free_handles_.front();
        free_handles_.pop_front();
        const std::size_t hi = static_cast<std::size_t>(h);
        handles_[hi] = PoolHandleWord::pack(0, 0, 0);
        lockHandleSpin(hi);
        return h;
    }
    const std::size_t n = handles_.size();
    if (max_handles_ > 0 && n >= max_handles_) {
        return kNull;
    }
    handle_spins_.emplace_back(0);
    handles_.push_back(PoolHandleWord::pack(0, 0, 0));
    lockHandleSpin(n);
    return static_cast<Handle>(n);
}

void PoolAllocator::recycleUnusedHandle(Handle h) {
    if (h == kNull) {
        return;
    }
    const std::size_t hi = static_cast<std::size_t>(h);
    {
        std::lock_guard<std::mutex> lock(handles_mu_);
        handles_[hi] = PoolHandleWord::pack(0, 0, 0);
        free_handles_.push_back(h);
    }
    unlockHandleSpin(hi);
}

PoolAllocator::Handle PoolAllocator::Allocate(std::size_t bytes) {
    const std::uint32_t size_class = PoolHandleWord::smallest_class_at_least(bytes);
    if (size_class == 0) {
        return kNull;
    }

    Handle h = newHandle();
    if (h == kNull) {
        return kNull;
    }
    const std::size_t hi = static_cast<std::size_t>(h);

    SizeClass& sc = size_class_table_[size_class];
    std::uint64_t slab_index = 0;
    std::uint32_t stripe_offset = 0;
    {
        std::lock_guard<std::mutex> lk(sc.bump_mu);
        slab_index = sc.next_slab_index;
        stripe_offset = sc.next_stripe_offset;
        if (stripe_offset + 1u < sc.blocks_per_slab) {
            sc.next_stripe_offset = stripe_offset + 1u;
        } else {
            sc.next_slab_index = slab_index + 1u;
            sc.next_stripe_offset = 0;
        }
    }

    void* pending_new_slab = nullptr;
    if (stripe_offset == 0) {
        unsigned backoff_us = 10;
        for (int attempt = 0; attempt < kMmapRetryMaxAttempts; ++attempt) {
            pending_new_slab =
                ::mmap(nullptr, sc.slab_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (pending_new_slab != MAP_FAILED) {
                break;
            }
            if (attempt + 1 >= kMmapRetryMaxAttempts) {
                recycleUnusedHandle(h);
                std::_Exit(kExitCodeMmapRetriesExhausted);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(backoff_us));
            backoff_us = std::min<unsigned>(backoff_us * 2u, 2000u);
        }
    }

    if (pending_new_slab != nullptr) {
        std::lock_guard<std::mutex> lk(sc.slab_append_mu);
        ensureRcuThreadRegistered();
        bool exists = false;
        SlabNode* it = nullptr;
        rcu_read_lock();
        cds_list_for_each_entry_rcu(it, &sc.slabs_head, link) {
            if (it->slab_index == slab_index) {
                exists = true;
                break;
            }
        }
        rcu_read_unlock();
        if (!exists) {
            SlabNode* node = nullptr;
            try {
                node = new SlabNode(slab_index, static_cast<std::uint8_t*>(pending_new_slab), sc.slab_bytes,
                                    sc.blocks_per_slab);
            } catch (...) {
                // Publish failure after bump reservation would strand waiters on this slab index.
                recycleUnusedHandle(h);
                std::_Exit(kExitCodeSlabPublishFailed);
            }
            cds_list_add_tail_rcu(&node->link, &sc.slabs_head);
            std::uint64_t observed = sc.slab_max_index.load(std::memory_order_relaxed);
            while (observed < slab_index &&
                   !sc.slab_max_index.compare_exchange_weak(observed, slab_index, std::memory_order_release,
                                                            std::memory_order_relaxed)) {
            }
            pending_new_slab = nullptr;
        }
    }
    if (pending_new_slab != nullptr) {
        ::munmap(pending_new_slab, sc.slab_bytes);
        pending_new_slab = nullptr;
    }

    ensureRcuThreadRegistered();
    for (;;) {
        const std::size_t slot_idx = static_cast<std::size_t>(stripe_offset);
        bool found = false;
        SlabNode* found_node = nullptr;
        SlabNode* head_node = nullptr;
        SlabNode* it = nullptr;
        rcu_read_lock();
        cds_list_for_each_entry_rcu(it, &sc.slabs_head, link) {
            if (head_node == nullptr) {
                head_node = it;
            }
            if (it->slab_index == slab_index) {
                found = true;
                found_node = it;
                break;
            }
        }

        std::uint64_t effective_base = sc.slab_base_index.load(std::memory_order_acquire);
        if (head_node != nullptr && head_node->slab_index > effective_base) {
            effective_base = head_node->slab_index;
        }
        if (slab_index < effective_base) {
            rcu_read_unlock();
            recycleUnusedHandle(h);
            return kNull;
        }

        if (found && slot_idx < found_node->rev_slots.size()) {
            std::uint8_t expected = 0;
            while (!found_node->slot_locks[slot_idx].compare_exchange_weak(
                expected, 1, std::memory_order_acquire, std::memory_order_relaxed)) {
                expected = 0;
            }
            found_node->rev_slots[slot_idx] = h;
            found_node->slot_locks[slot_idx].store(0, std::memory_order_release);
            rcu_read_unlock();
            break;
        }
        rcu_read_unlock();
        std::this_thread::yield();
    }

    {
        std::lock_guard<std::mutex> lock(handles_mu_);
        handles_[hi] = PoolHandleWord::pack(size_class, slab_index, stripe_offset);
    }
    unlockHandleSpin(hi);
    return h;
}

void PoolAllocator::Deallocate(Handle) {}

void PoolAllocator::Reallocate(Handle, std::size_t) {}

PoolAllocator::ReadGuard PoolAllocator::LoadRead(Handle) const {
    return {};
}

PoolAllocator::WriteGuard PoolAllocator::LoadWrite(Handle) {
    return {};
}

std::size_t PoolAllocator::GetBlockSize(Handle) const {
    return 0;
}

}  // namespace axiom
