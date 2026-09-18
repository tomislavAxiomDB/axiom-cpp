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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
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

// LoadRead/LoadWrite only translate; they do not pin or lock the returned
// address. A peer's donor pull can move that allocation before a raw read or
// write uses it. The old stress fixture violated that lifetime and produced
// "payload mismatch before move" on the unchanged allocator as well. Keep
// every payload check, using protected access, and prove the lifetime edge.
bool CheckProtectedRelocation(Pool& pool) {
    constexpr size_t bytes = 64;
    const auto ci = axiom::PoolHandleWord::smallest_class_at_least(bytes);
    const size_t slots = pool.GetDiag(ci).blocks_per_slab;
    std::vector<Pool::Handle> handles(2 * slots);
    std::array<uint8_t, bytes> payload{};
    for (size_t i = 0; i != handles.size(); ++i) {
        Fill(payload.data(), bytes, i + 1);
        handles[i] = pool.AllocateInit(bytes, payload.data(), bytes);
        if (!handles[i]) return false;
    }
    uint64_t packed = 0;
    if (!pool.handle_table().lookup_and_lock(handles[0], &packed)) return false;
    const auto* held = pool.LoadRead(handles[0]);
    auto independent = std::async(std::launch::async, [&] { pool.Deallocate(handles[slots]); });
    const bool progressed = independent.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool held_good = Check(held, bytes, 1) && pool.LoadRead(handles[0]) == held;
    pool.handle_table().unlock_handle(handles[0], packed);
    independent.get();
    // Drain the rest of the donor slab. The cached address must no longer be
    // used: its handle follows the relocation, but the raw pointer does not.
    std::thread mover([&] {
        for (size_t i = slots + 1; i != handles.size(); ++i) pool.Deallocate(handles[i]);
    });
    mover.join();
    bool ok = progressed && held_good && pool.LoadRead(handles[0]) != held;
    for (size_t i = 0; i != slots; ++i) {
        const bool read = pool.Read(handles[i], 0, 0, bytes, payload.data()).ok;
        ok = ok && read && Check(payload.data(), bytes, i + 1);
        pool.Deallocate(handles[i]);
    }
    return ok && pool.handle_table().live_handles() == 0;
}
}  // namespace

int main() {
    Pool pool;
    if (!CheckProtectedRelocation(pool)) {
        std::cerr << "protected relocation/lifetime check failed\n";
        return 1;
    }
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
                    if (!pool.Read(s.h, 0, 0, cur, buf.data()).ok || !Check(buf.data(), cur, s.tag)) {
                        ok.store(false); std::cerr << "payload mismatch before move\n"; return;
                    }
                    const size_t next = cur == kLarge ? kSmall : kLarge;
                    if ((rng() & 3) == 0) {
                        pool.Deallocate(s.h);
                        s.tag = (static_cast<uint64_t>(t) << 40) | (rng() & 0xffffffffull);
                        Fill(buf.data(), next, s.tag);
                        s.h = pool.AllocateInit(next, buf.data(), next);
                    } else {
                        s.h = pool.Reallocate(s.h, next);
                        const size_t preserved = std::min(cur, next);
                        if (!pool.Read(s.h, 0, 0, preserved, buf.data()).ok ||
                            !Check(buf.data(), preserved, s.tag)) {
                            ok.store(false); std::cerr << "payload lost across resize\n"; return;
                        }
                        if (next > cur) {
                            Fill(buf.data(), next, s.tag);
                            if (!pool.Write(s.h, 0, 0, next, buf.data()).ok) {
                                ok.store(false); std::cerr << "payload write failed after growth\n"; return;
                            }
                        }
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
            std::array<uint8_t, kLarge> buf{};
            if (!pool.Read(s.h, 0, 0, n, buf.data()).ok || !Check(buf.data(), n, s.tag)) {
                std::cerr << "final payload mismatch\n"; return 1;
            }
            pool.Deallocate(s.h);
        }
    std::cout << "rinne donor convoy: " << ops.load() << " concurrent moves over drained base slabs completed\n";
    return 0;
}
