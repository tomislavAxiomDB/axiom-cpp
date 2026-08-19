#include "memtable.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <set>
#include <thread>
#include <vector>

namespace {

bool Expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << message << '\n';
    return false;
}

}  // namespace

int main() {
    axiom::MemtablePool::Instance().SetCapCount(0);

    // The controller grows on one generation of evidence, but requires two
    // completed generations before shrinking. Counts are powers of two so
    // small census noise does not continually change geometry.
    {
        using Action = axiom::MemtableShardPolicy::Action;
        axiom::MemtableShardPolicy policy(32);
        auto d = policy.Next(32, 16);
        if (!Expect(d.shards == 32 && d.action == Action::kHold,
                    "shard policy shrank without hysteresis")) return 1;
        d = policy.Next(32, 16);
        if (!Expect(d.shards == 16 && d.action == Action::kShrink,
                    "shard policy did not shrink after confirmation")) return 1;
        d = policy.Next(16, 17);
        if (!Expect(d.shards == 32 && d.action == Action::kGrow,
                    "shard policy did not grow immediately")) return 1;
    }

    // Writer counts round up to stable stripe counts instead of producing one
    // geometry for every small change in the census.
    {
        using Action = axiom::MemtableShardPolicy::Action;
        axiom::MemtableShardPolicy policy(64);
        auto d = policy.Next(16, 16);
        if (!Expect(d.shards == 16 && d.action == Action::kHold,
                    "matched writer count caused spurious shard growth")) return 1;
        d = policy.Next(16, 9);
        if (!Expect(d.shards == 16 && d.action == Action::kHold,
                    "writer target was not rounded to a stable stripe count")) {
            return 1;
        }
    }

    {
        using Action = axiom::MemtableShardPolicy::Action;
        axiom::MemtableShardPolicy fixed(32, false);
        const auto d = fixed.Next(32, 4);
        if (!Expect(d.shards == 32 && d.action == Action::kHold,
                    "fixed shard policy changed geometry")) return 1;
    }

    // Four writers must consume an eight-shard generation without ever
    // sharing a shard: each writer owns one shard until full, then claims one
    // of the still-unowned shards. This is precisely the writers<shards case
    // that the old global round-robin fallback turned into lock migration.
    {
        constexpr size_t kWriters = 4;
        axiom::MemtableSet set(8, 64u << 10, 128);
        std::array<std::array<axiom::Memtable*, 2>, kWriters> leases{};
        std::array<bool, kWriters> failed{};
        std::vector<std::thread> writers;
        for (size_t writer = 0; writer < kWriters; ++writer) {
            writers.emplace_back([&, writer] {
                std::array<uint8_t, 64> value{};
                uint64_t seq = writer * 100000;
                leases[writer][0] = set.SelectMemtable(writer);
                for (size_t attempt = 0; attempt < 10000; ++attempt) {
                    axiom::Memtable* memtable = set.SelectMemtable(writer);
                    if (!memtable) {
                        failed[writer] = true;
                        return;
                    }
                    if (memtable != leases[writer][0]) {
                        leases[writer][1] = memtable;
                        return;
                    }
                    std::array<uint8_t, 16> key{};
                    const uint64_t unique = (writer << 48) | seq++;
                    std::memcpy(key.data(), &unique, sizeof(unique));
                    if (memtable->Put(key.data(), key.size(), value.data(),
                                      value.size(), seq) ==
                        axiom::Memtable::PutResult::kTooLarge) {
                        failed[writer] = true;
                        return;
                    }
                }
                failed[writer] = true;
            });
        }
        for (auto& writer : writers) writer.join();

        std::set<axiom::Memtable*> unique_leases;
        for (size_t writer = 0; writer < kWriters; ++writer) {
            if (!Expect(!failed[writer] && leases[writer][0] != nullptr &&
                            leases[writer][1] != nullptr,
                        "writer did not advance to a second leased shard")) {
                return 1;
            }
            unique_leases.insert(leases[writer][0]);
            unique_leases.insert(leases[writer][1]);
        }
        if (!Expect(unique_leases.size() == 8,
                    "writers shared while unowned shards were available") ||
            !Expect(set.ObservedWriterCount() == kWriters,
                    "generation writer census is wrong") ||
            !Expect(set.LeasedShardCount() == 8,
                    "leased-shard accounting is wrong") ||
            !Expect(set.LeaseMissCount() == 0,
                    "lease contention was reported with spare shards")) {
            return 1;
        }
    }

    // Three simultaneous writers and two shards necessarily share. The set
    // reports that pressure separately from the stable writer census.
    {
        axiom::MemtableSet set(2, 1u << 20, 128);
        std::atomic<size_t> ready{0};
        std::atomic<bool> go{false};
        std::array<axiom::Memtable*, 3> selected{};
        std::vector<std::thread> writers;
        for (size_t writer = 0; writer < selected.size(); ++writer) {
            writers.emplace_back([&, writer] {
                ready.fetch_add(1, std::memory_order_release);
                while (!go.load(std::memory_order_acquire))
                    std::this_thread::yield();
                selected[writer] = set.SelectMemtable(writer);
            });
        }
        while (ready.load(std::memory_order_acquire) != selected.size())
            std::this_thread::yield();
        go.store(true, std::memory_order_release);
        for (auto& writer : writers) writer.join();

        if (!Expect(selected[0] && selected[1] && selected[2],
                    "oversubscribed selection unexpectedly failed") ||
            !Expect(set.ObservedWriterCount() == 3,
                    "oversubscribed writer census is wrong") ||
            !Expect(set.LeasedShardCount() == 2,
                    "oversubscribed generation did not lease both shards") ||
            !Expect(set.LeaseMissCount() == 1,
                    "oversubscribed generation did not report one lease miss")) {
            return 1;
        }
    }

    std::cout << "memtable shard lease test passed\n";
    return 0;
}
