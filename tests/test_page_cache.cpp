#include "page_cache.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
thread_local size_t allocation_calls = 0;
thread_local size_t reclamation_calls = 0;
}
void* operator new(std::size_t bytes) {
    ++allocation_calls;
    if (void* memory = std::malloc(bytes ? bytes : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept {
    if (memory) ++reclamation_calls;
    std::free(memory);
}
void operator delete(void* memory, std::size_t) noexcept { ::operator delete(memory); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete[](void* memory) noexcept { ::operator delete(memory); }
void operator delete[](void* memory, std::size_t) noexcept { ::operator delete(memory); }

namespace axiom {
struct PageCacheTestPeer {
    static void HoldCopy(PageCache& cache, const PageCache::Key& key,
                         std::promise<void>& entered, std::future<void>& release) {
        auto& shard = cache.shards_[cache.ShardOf(PageCache::KeyHash{}(key))];
        std::lock_guard<std::mutex> lock(shard.mu);
        entered.set_value();
        release.wait();
    }
};
}

namespace {

using Cache = axiom::PageCache;
using Page = std::array<uint64_t, 4096 / sizeof(uint64_t)>;
constexpr size_t kPageBytes = 4096;
constexpr size_t kKiB = 1024;

void Check(bool condition, const char* expression, int line) {
    if (!condition) {
        throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
    }
}

// Keep all checks active in Release/RelWithDebInfo builds.
#define CHECK(expression) Check((expression), #expression, __LINE__)

Cache::Key KeyFor(uint64_t index) {
    return {1 + index % 4, 7 + index % 11, index};
}

Page Contents(const Cache::Key& key) {
    Page page{};
    uint64_t value = key.incarnation * 0x9e3779b97f4a7c15ULL;
    value ^= key.sstable_id * 0xbf58476d1ce4e5b9ULL;
    value ^= key.page * 0x94d049bb133111ebULL;
    for (size_t i = 0; i < page.size(); ++i) {
        value ^= value >> 27;
        value *= 0x3c79ac492ba7b653ULL;
        value += i + 1;
        page[i] = value;
    }
    return page;
}

size_t ExpectedShards(size_t budget) {
    return std::min<size_t>(64, budget / kPageBytes);
}

size_t ExpectedSlots(size_t budget) {
    const size_t shards = ExpectedShards(budget);
    return shards ? (budget / kPageBytes / shards) * shards : 0;
}

void TestBudget(size_t budget) {
    Cache cache(budget);
    const size_t expected_slots = ExpectedSlots(budget);
    const auto initial = cache.GetStats();
    CHECK(initial.budget_bytes == budget);
    CHECK(initial.slots == expected_slots);
    CHECK(initial.resident == 0);
    CHECK(initial.hits == 0 && initial.misses == 0 && initial.inserts == 0);
    CHECK(initial.evictions == 0 && initial.drops == 0);
    CHECK(cache.enabled() == (expected_slots != 0));

    Page output{};
    if (!expected_slots) {
        const auto key = KeyFor(0);
        const auto page = Contents(key);
        cache.Insert(key, page.data());
        CHECK(!cache.Lookup(key, output.data()));
        cache.DropIncarnation(key.incarnation);
        const auto disabled = cache.GetStats();
        CHECK(disabled.slots == 0 && disabled.resident == 0);
        CHECK(disabled.hits == 0 && disabled.misses == 0);
        CHECK(disabled.inserts == 0 && disabled.evictions == 0 && disabled.drops == 0);
        return;
    }

    // Fill every shard exactly to capacity. In particular, this checks that
    // legacy budgets still route by KeyHash % 64 and round down per shard.
    const size_t shards = ExpectedShards(budget);
    const size_t per_shard = expected_slots / shards;
    std::vector<size_t> filled(shards, 0);
    std::vector<Cache::Key> keys;
    for (uint64_t index = 0; keys.size() != expected_slots; ++index) {
        CHECK(index < 1000000);
        const auto key = KeyFor(index);
        const size_t shard = Cache::KeyHash{}(key) % shards;
        if (filled[shard] == per_shard) continue;
        const auto page = Contents(key);
        cache.Insert(key, page.data());
        keys.push_back(key);
        ++filled[shard];
    }
    for (const auto& key : keys) {
        CHECK(cache.Lookup(key, output.data()));
        CHECK(output == Contents(key));
    }
    const auto full = cache.GetStats();
    CHECK(full.resident == expected_slots);
    CHECK(full.inserts == expected_slots && full.evictions == 0);
    CHECK(full.resident * kPageBytes <= budget);

    // Duplicate insert is a no-op; cached bytes are immutable for this key.
    const auto repeated = Contents(keys.front());
    cache.Insert(keys.front(), repeated.data());
    CHECK(cache.GetStats().inserts == full.inserts);
    CHECK(cache.Lookup(keys.front(), output.data()));
    CHECK(output == repeated);

    // Every page has one of these four incarnations. Dropping all of them
    // clears residency, but keeps the fixed, reusable payload allocation.
    for (uint64_t incarnation = 1; incarnation <= 4; ++incarnation) {
        cache.DropIncarnation(incarnation);
    }
    const auto empty = cache.GetStats();
    CHECK(empty.resident == 0 && empty.drops == expected_slots);
    CHECK(empty.slots == expected_slots);
    CHECK(!cache.Lookup(keys.front(), output.data()));
    cache.Insert(keys.front(), repeated.data());
    CHECK(cache.Lookup(keys.front(), output.data()));
    CHECK(output == repeated);
    CHECK(cache.GetStats().resident == 1);
}

std::vector<Cache::Key> CollidingKeys(size_t shards, size_t count) {
    std::vector<Cache::Key> keys;
    for (uint64_t index = 0; keys.size() < count; ++index) {
        CHECK(index < 1000000);
        const auto key = KeyFor(index);
        if (Cache::KeyHash{}(key) % shards == 0) keys.push_back(key);
    }
    return keys;
}

void TestSingleSlotEviction() {
    Cache cache(kPageBytes);
    const auto keys = CollidingKeys(1, 2);
    const auto first = Contents(keys[0]);
    const auto second = Contents(keys[1]);
    Page output{};
    cache.Insert(keys[0], first.data());
    CHECK(cache.Lookup(keys[0], output.data()));
    CHECK(output == first);
    cache.Insert(keys[1], second.data());
    CHECK(!cache.Lookup(keys[0], output.data()));
    CHECK(cache.Lookup(keys[1], output.data()));
    CHECK(output == second);
    const auto stats = cache.GetStats();
    CHECK(stats.slots == 1 && stats.resident == 1);
    CHECK(stats.inserts == 2 && stats.evictions == 1);
}

void TestSingleSlotReplacementWithoutAllocation(size_t budget) {
    Cache cache(budget);
    const auto keys = CollidingKeys(ExpectedShards(budget), 2);
    const auto first = Contents(keys[0]);
    const auto second = Contents(keys[1]);
    Page output{};
    const size_t allocated = allocation_calls;
    const size_t reclaimed = reclamation_calls;
    for (size_t i = 0; i < 512; ++i) {
        const size_t which = i % keys.size();
        const auto& data = which ? second : first;
        cache.Insert(keys[which], data.data());
        CHECK(cache.Lookup(keys[which], output.data()) && output == data);
        CHECK(!cache.Lookup(keys[1 - which], output.data()));
    }
    // Duplicate insert must preserve the original page, even if the caller's
    // buffer differs. Neither a hit nor replacement allocates a map node.
    cache.Insert(keys[1], first.data());
    CHECK(cache.Lookup(keys[1], output.data()) && output == second);
    CHECK(allocation_calls == allocated && reclamation_calls == reclaimed);
    const auto full = cache.GetStats();
    CHECK(full.resident == 1 && full.inserts == 512 && full.evictions == 511);

    cache.DropFile(keys[1].incarnation, keys[1].sstable_id + 1);
    CHECK(cache.Lookup(keys[1], output.data()) && output == second);
    cache.DropFile(keys[1].incarnation, keys[1].sstable_id);
    CHECK(!cache.Lookup(keys[1], output.data()));
    CHECK(cache.GetStats().resident == 0 && cache.GetStats().drops == 1);
    cache.DropFile(keys[1].incarnation, keys[1].sstable_id);
    cache.Insert(keys[1], second.data());
    const auto refilled = cache.GetStats();
    CHECK(refilled.resident == 1 && refilled.drops == 1 &&
          refilled.inserts == 513 && refilled.evictions == 512);
    CHECK(allocation_calls == allocated && reclamation_calls == reclaimed);
}

void TestZeroIdentityIsNotEmpty() {
    Cache cache(kPageBytes);
    const Cache::Key zero{};
    const auto contents = Contents(zero);
    Page output{};
    CHECK(!cache.Lookup(zero, output.data()));
    cache.Insert(zero, contents.data());
    CHECK(cache.Lookup(zero, output.data()) && output == contents);
    cache.DropFile(0, 1);
    CHECK(cache.Lookup(zero, output.data()));
    cache.DropFile(0, 0);
    CHECK(!cache.Lookup(zero, output.data()));
    CHECK(cache.GetStats().resident == 0 && cache.GetStats().drops == 1);
}

void TestIndependentMissDoesNotWaitForCopy() {
    Cache cache(64 * kKiB);
    const auto keys = CollidingKeys(ExpectedShards(64 * kKiB), 2);
    CHECK(Cache::KeyHash{}(keys[0]) != Cache::KeyHash{}(keys[1]));
    const auto page = Contents(keys[0]);
    cache.Insert(keys[0], page.data());
    std::promise<void> entered, release;
    auto released = release.get_future();
    auto held = std::async(std::launch::async, [&] {
        axiom::PageCacheTestPeer::HoldCopy(cache, keys[0], entered, released);
    });
    entered.get_future().wait();
    auto miss = std::async(std::launch::async, [&] {
        Page output{};
        return cache.Lookup(keys[1], output.data());
    });
    auto hit = std::async(std::launch::async, [&] {
        Page output{};
        return cache.Lookup(keys[0], output.data()) && output == page;
    });
    const bool progressed = miss.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool protected_copy = hit.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
    // Release before checks/get, so failure cannot strand async teardown.
    release.set_value();
    held.get();
    CHECK(progressed && !miss.get());
    CHECK(protected_copy && hit.get());
}

void TestClockSecondChance() {
    // Four slots per legacy shard let us distinguish second chance from FIFO.
    Cache cache(1024 * kKiB);
    const auto keys = CollidingKeys(64, 6);
    auto insert = [&](size_t i) {
        const auto page = Contents(keys[i]);
        cache.Insert(keys[i], page.data());
    };
    Page output{};
    for (size_t i = 0; i < 5; ++i) insert(i);
    // Inserting key 4 swept all reference bits and evicted key 0. Touching
    // key 1 now gives it a second chance; the next victim must be key 2.
    CHECK(!cache.Lookup(keys[0], output.data()));
    CHECK(cache.Lookup(keys[1], output.data()));
    CHECK(output == Contents(keys[1]));
    insert(5);
    CHECK(cache.Lookup(keys[1], output.data()));
    CHECK(output == Contents(keys[1]));
    CHECK(!cache.Lookup(keys[2], output.data()));
    for (size_t i = 3; i < 6; ++i) {
        CHECK(cache.Lookup(keys[i], output.data()));
        CHECK(output == Contents(keys[i]));
    }
    const auto stats = cache.GetStats();
    CHECK(stats.resident == 4 && stats.inserts == 6 && stats.evictions == 2);
}

void TestIdentityAndRetirement() {
    Cache cache(1024 * kKiB);  // Four identities fit even if all hashes collide.
    const std::array<Cache::Key, 4> keys{{
        {21, 33, 44}, {22, 33, 44}, {21, 34, 44}, {21, 33, 45}
    }};
    for (const auto& key : keys) {
        const auto page = Contents(key);
        cache.Insert(key, page.data());
    }
    Page output{};
    for (const auto& key : keys) {
        CHECK(cache.Lookup(key, output.data()));
        CHECK(output == Contents(key));
    }
    cache.DropIncarnation(21);
    CHECK(cache.GetStats().drops == 3);
    CHECK(cache.GetStats().resident == 1);
    for (const auto& key : keys) {
        CHECK(cache.Lookup(key, output.data()) == (key.incarnation == 22));
        if (key.incarnation == 22) CHECK(output == Contents(key));
    }
    cache.DropIncarnation(21);  // Retirement is idempotent.
    CHECK(cache.GetStats().drops == 3);
    const Cache::Key replacement{23, 33, 44};
    const auto page = Contents(replacement);
    cache.Insert(replacement, page.data());
    CHECK(cache.Lookup(replacement, output.data()));
    CHECK(output == page);
    CHECK(!cache.Lookup(keys[0], output.data()));
}

void TestConcurrentCopies(size_t budget) {
    Cache cache(budget);
    constexpr size_t kThreads = 8;
    constexpr size_t kIterations = 3000;
    std::atomic<size_t> ready{0};
    std::atomic<bool> start{false};
    std::atomic<bool> valid{true};
    std::atomic<uint64_t> verified_hits{0};
    std::vector<std::thread> threads;
    for (size_t worker = 0; worker < kThreads; ++worker) {
        threads.emplace_back([&, worker] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            Page output{};
            uint64_t hits = 0;
            for (size_t iteration = 0; iteration < kIterations; ++iteration) {
                const auto key = KeyFor((iteration * 17 + worker * 29) % 128);
                const auto page = Contents(key);
                cache.Insert(key, page.data());
                // Eviction/retirement between Insert and Lookup may miss, but
                // a hit must always copy this identity's entire untorn page.
                if (cache.Lookup(key, output.data())) {
                    if (output != page) valid.store(false, std::memory_order_relaxed);
                    ++hits;
                }
                if (iteration % 17 == 0) cache.DropIncarnation(1 + iteration % 4);
                if (iteration % 97 == 0) {
                    const auto stats = cache.GetStats();
                    if (stats.resident > stats.slots ||
                        stats.slots * kPageBytes > budget) {
                        valid.store(false, std::memory_order_relaxed);
                    }
                }
            }
            verified_hits.fetch_add(hits, std::memory_order_relaxed);
        });
    }
    while (ready.load(std::memory_order_acquire) != kThreads) std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();
    CHECK(valid.load(std::memory_order_relaxed));
    CHECK(verified_hits.load(std::memory_order_relaxed) != 0);
    const auto stats = cache.GetStats();
    CHECK(stats.slots == ExpectedSlots(budget));
    CHECK(stats.resident <= stats.slots);
}

}  // namespace

int main() {
    try {
        for (size_t budget : {size_t{0}, size_t{1}, kPageBytes - 1,
                              4 * kKiB, 8 * kKiB, 12 * kKiB, 16 * kKiB,
                              32 * kKiB, 60 * kKiB, 64 * kKiB, 128 * kKiB,
                              252 * kKiB, 256 * kKiB, 257 * kKiB, 260 * kKiB,
                              512 * kKiB, 8 * 1024 * kKiB}) {
            TestBudget(budget);
        }
        Cache zero_page_size(64 * kKiB, 0);
        CHECK(!zero_page_size.enabled());
        CHECK(zero_page_size.GetStats().slots == 0);
        TestSingleSlotEviction();
        for (size_t budget : {4 * kKiB, 64 * kKiB, 256 * kKiB})
            TestSingleSlotReplacementWithoutAllocation(budget);
        TestZeroIdentityIsNotEmpty();
        TestIndependentMissDoesNotWaitForCopy();
        TestClockSecondChance();
        TestIdentityAndRetirement();
        for (size_t budget : {4 * kKiB, 64 * kKiB, 256 * kKiB}) {
            TestConcurrentCopies(budget);
        }
        std::cout << "page cache budgets, CLOCK, identity and concurrent copies passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "page cache test failed: " << error.what() << '\n';
        return 1;
    }
}
