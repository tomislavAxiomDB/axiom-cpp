// Many concurrent movers over a nearly drained base slab must never livelock
// in the donor scan. 2026-09-16, 5B raw-NVMe load: 12 route/partition workers
// spun at 100% CPU in PoolAllocator::Reallocate/Deallocate (acquireScanSlot +
// donor bitmap scan) for minutes with no progress after every scan pass saw
// only transient skips. The scan now bounds those retries and leaves the hole.
// This test drives that shape: a small population in one size class, most of
// it freed so the base slab is nearly empty, then 32 threads reallocating and
// freeing/allocating the survivors concurrently. It must finish within the
// watchdog and every surviving block must still read back its payload.
#include "pool_allocator.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <thread>
#include <vector>

namespace {
using Pool = axiom::PoolAllocator;
struct Slot { Pool::Handle h = Pool::kNull; uint64_t tag = 0; };
void Fill(uint8_t* dst, size_t n, uint64_t tag) {
    for (size_t i = 0; i < n; ++i) dst[i] = static_cast<uint8_t>((tag * 131 + i * 7) & 0xff);
}
bool Check(const uint8_t* src, size_t n, uint64_t tag) {
    for (size_t i = 0; i < n; ++i)
        if (src[i] != static_cast<uint8_t>((tag * 131 + i * 7) & 0xff)) return false;
    return true;
}
}  // namespace

int main() {
    Pool pool;
    constexpr int kThreads = 32;
    constexpr size_t kPerThread = 512;
    constexpr size_t kSmall = 96, kLarge = 224;   // two size classes
    std::vector<std::vector<Slot>> slots(kThreads, std::vector<Slot>(kPerThread));
    // Populate, then free 7 of every 8 so the base slabs are nearly drained.
    uint64_t tag = 1;
    for (int t = 0; t < kThreads; ++t) {
        for (size_t i = 0; i < kPerThread; ++i) {
            std::array<uint8_t, kLarge> buf{};
            const size_t n = (i & 1) ? kLarge : kSmall;
            Fill(buf.data(), n, tag);
            slots[t][i] = {pool.AllocateInit(n, buf.data(), n), tag++};
            if (slots[t][i].h == Pool::kNull) { std::cerr << "alloc failed\n"; return 1; }
        }
    }
    for (int t = 0; t < kThreads; ++t)
        for (size_t i = 0; i < kPerThread; ++i)
            if (i % 8 != 3) { pool.Deallocate(slots[t][i].h); slots[t][i].h = Pool::kNull; }

    std::atomic<bool> ok{true};
    std::atomic<uint64_t> ops{0};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            std::mt19937_64 rng(0xC0FFEE + t);
            std::array<uint8_t, kLarge> buf{};
            for (int round = 0; round < 400 && ok.load(); ++round) {
                for (size_t i = 3; i < kPerThread; i += 8) {
                    Slot& s = slots[t][i];
                    const size_t cur = pool.GetBlockSize(s.h) >= kLarge ? kLarge : kSmall;
                    // verify, then move to the other size class (shrink/grow) or churn free/alloc
                    const uint8_t* p = pool.LoadRead(s.h);
                    if (!Check(p, cur, s.tag)) { ok.store(false); std::cerr << "payload mismatch before move\n"; return; }
                    const size_t next = cur == kLarge ? kSmall : kLarge;
                    if ((rng() & 3) == 0) {
                        pool.Deallocate(s.h);
                        s.tag = (static_cast<uint64_t>(t) << 40) | (rng() & 0xffffffffull);
                        Fill(buf.data(), next, s.tag);
                        s.h = pool.AllocateInit(next, buf.data(), next);
                    } else {
                        s.h = pool.Reallocate(s.h, next);
                        uint8_t* w = pool.LoadWrite(s.h);
                        if (next > cur) Fill(w, next, s.tag);
                        else if (!Check(w, next, s.tag)) { ok.store(false); std::cerr << "payload lost across shrink\n"; return; }
                    }
                    if (s.h == Pool::kNull) { ok.store(false); std::cerr << "move failed\n"; return; }
                    ops.fetch_add(1, std::memory_order_relaxed);
                }
                if (std::chrono::steady_clock::now() > deadline) { ok.store(false); std::cerr << "watchdog: donor convoy did not finish\n"; return; }
            }
        });
    }
    for (auto& w : workers) w.join();
    if (!ok.load()) return 1;
    for (int t = 0; t < kThreads; ++t)
        for (size_t i = 3; i < kPerThread; i += 8) {
            Slot& s = slots[t][i];
            const size_t n = pool.GetBlockSize(s.h) >= kLarge ? kLarge : kSmall;
            if (!Check(pool.LoadRead(s.h), n, s.tag)) { std::cerr << "final payload mismatch\n"; return 1; }
            pool.Deallocate(s.h);
        }
    std::cout << "rinne donor convoy: " << ops.load() << " concurrent moves over drained base slabs completed\n";
    return 0;
}
