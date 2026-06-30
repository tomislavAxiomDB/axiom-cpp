#ifndef AXIOM_DECOMMIT_QUEUE_H
#define AXIOM_DECOMMIT_QUEUE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <sys/mman.h>

namespace axiom {
struct LargeTierState;
class PoolAllocator;
}

#if defined(__x86_64__) || defined(__i386__)
#include <emmintrin.h>
#endif

namespace axiom {

inline void rinne_pause() {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#endif
}

// Single-flight decommit queue. One thread at a time drains the batch via
// madvise(MADV_DONTNEED), so at most one madvise is in flight in the kernel
// — eliminating concurrent TLB-shootdown IPI storms when many threads would
// otherwise madvise in parallel.
//
// Producers serialize on a tiny append_lock so the drainer can never observe
// a half-written slot (the naïve `slot = fetch_add; entries[slot] = {a,l}`
// pattern races: a drainer reading the new tail can see torn entry stores).
// Drainer holds a separate flush_lock and never blocks producers from
// writing into already-drained slots.
struct DecommitQueue {
    static constexpr int kMaxPending = 4096;

    struct Entry {
        void*                    addr;
        std::size_t              len;
        axiom::LargeTierState*   reclaim = nullptr;
        axiom::PoolAllocator*    resize_pool = nullptr;
        std::uint64_t            resize_handle = 0;
        std::uint32_t            threshold_pages = 0;
        void*                    expected_region = nullptr;
    };

    alignas(64) Entry entries[kMaxPending] = {};
    alignas(64) std::atomic<int> head{0};
    alignas(64) std::atomic<int> tail{0};
    alignas(64) std::atomic<int> append_lock{0};
    alignas(64) std::atomic<int> flush_lock{0};

#ifdef POOL_DIAG
    std::atomic<std::uint64_t> total_appends{0};
    std::atomic<std::uint64_t> total_drain_rounds{0};
    std::atomic<std::uint64_t> total_madvise_calls{0};
    std::atomic<std::uint64_t> total_full_waits{0};
#endif

    static void reclaim_to_tier(void* ptr, axiom::LargeTierState* ts);
    static void validated_decommit(Entry& e);

    void reset() {
        head.store(0, std::memory_order_relaxed);
        tail.store(0, std::memory_order_relaxed);
        append_lock.store(0, std::memory_order_relaxed);
        flush_lock.store(0, std::memory_order_relaxed);
    }

    void append(void* addr, std::size_t len,
                axiom::LargeTierState* reclaim = nullptr) {
        // Acquire append_lock — drainer doesn't take this, only producers do.
        while (append_lock.exchange(1, std::memory_order_acquire) != 0)
            rinne_pause();

        int t = tail.load(std::memory_order_relaxed);

        // If the ring is full, drop append_lock, drain, retake. Avoids
        // overwriting a slot the drainer hasn't consumed yet.
        while (t - head.load(std::memory_order_acquire) >= kMaxPending) {
#ifdef POOL_DIAG
            total_full_waits.fetch_add(1, std::memory_order_relaxed);
#endif
            append_lock.store(0, std::memory_order_release);
            try_drain();
            while (append_lock.exchange(1, std::memory_order_acquire) != 0)
                rinne_pause();
            t = tail.load(std::memory_order_relaxed);
        }

        int slot = t % kMaxPending;
        entries[slot] = {addr, len, reclaim};
        // Release-store of tail publishes the entry write to drainer's
        // acquire-load of tail.
        tail.store(t + 1, std::memory_order_release);

        append_lock.store(0, std::memory_order_release);

#ifdef POOL_DIAG
        total_appends.fetch_add(1, std::memory_order_relaxed);
#endif
    }

    void try_drain() {
        // TTAS: relaxed peek avoids bouncing the cache line when held.
        if (flush_lock.load(std::memory_order_relaxed) != 0) return;
        int expected = 0;
        if (!flush_lock.compare_exchange_strong(expected, 1,
                std::memory_order_acquire, std::memory_order_relaxed))
            return;

        int h = head.load(std::memory_order_relaxed);
        for (;;) {
            int t = tail.load(std::memory_order_acquire);
            if (t == h) {
                // Release lock and re-check — an appender that ran during
                // our drain saw flush_lock held and bailed from try_drain;
                // we must catch its entry before letting go.
                flush_lock.store(0, std::memory_order_release);
                if (tail.load(std::memory_order_acquire) == h) return;
                int e = 0;
                if (!flush_lock.compare_exchange_strong(e, 1,
                        std::memory_order_acquire, std::memory_order_relaxed))
                    return;  // someone else picked it up
                continue;
            }
            int count = t - h;
            for (int i = 0; i < count; ++i) {
                int slot = (h + i) % kMaxPending;
                Entry& e = entries[slot];
                if (e.resize_handle) {
                    validated_decommit(e);
                } else {
                    ::madvise(e.addr, e.len, MADV_DONTNEED);
                    if (e.reclaim)
                        reclaim_to_tier(e.addr, e.reclaim);
                }
            }
            head.store(t, std::memory_order_release);
#ifdef POOL_DIAG
            total_drain_rounds.fetch_add(1, std::memory_order_relaxed);
            total_madvise_calls.fetch_add(static_cast<std::uint64_t>(count),
                                          std::memory_order_relaxed);
#endif
            h = t;
        }
    }
};

inline DecommitQueue& rinne_decommit_queue() {
    static DecommitQueue q;
    return q;
}

inline void rinne_decommit(void* addr, std::size_t len,
                           axiom::LargeTierState* reclaim = nullptr) {
    DecommitQueue& q = rinne_decommit_queue();
    q.append(addr, len, reclaim);
    q.try_drain();
}

inline void rinne_decommit_validated(void* addr, std::size_t len,
                                     axiom::PoolAllocator* pool,
                                     std::uint64_t handle,
                                     std::uint32_t threshold_pages,
                                     void* expected_region) {
    DecommitQueue& q = rinne_decommit_queue();

    while (q.append_lock.exchange(1, std::memory_order_acquire) != 0)
        rinne_pause();

    int t = q.tail.load(std::memory_order_relaxed);
    while (t - q.head.load(std::memory_order_acquire) >= DecommitQueue::kMaxPending) {
        q.append_lock.store(0, std::memory_order_release);
        q.try_drain();
        while (q.append_lock.exchange(1, std::memory_order_acquire) != 0)
            rinne_pause();
        t = q.tail.load(std::memory_order_relaxed);
    }

    int slot = t % DecommitQueue::kMaxPending;
    q.entries[slot] = {addr, len, nullptr, pool, handle, threshold_pages, expected_region};
    q.tail.store(t + 1, std::memory_order_release);
    q.append_lock.store(0, std::memory_order_release);

    q.try_drain();
}

}  // namespace axiom

#endif  // AXIOM_DECOMMIT_QUEUE_H
