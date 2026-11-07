#include "memtable.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {
struct MemtableSlotStorageTestPeer {
    static std::atomic<Memtable::SlotId>* Data(const Memtable& m) {
        return m.slots_.pointer;
    }
    static size_t Count(const Memtable& m) { return m.slots_.count; }
    static bool Borrowed(const Memtable& m) { return m.owned_slots_.empty(); }
};
}

namespace {
size_t target_bytes = 0;
void* target_address = nullptr;
size_t maps = 0;
size_t unmaps = 0;
bool tracking = false;
bool fail_next_map = false;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void OwnedRecyclers() {
    using namespace axiom;
    auto a = std::make_shared<MemtableRecyclers>();
    auto b = std::make_shared<MemtableRecyclers>();
    a->tables.SetCapCount(1); a->slabs.SetRetentionCap(1u << 20);
    b->tables.SetCapCount(2); b->slabs.SetRetentionCap(2u << 20);
    const uint8_t key[] = {1, 2}, value[] = {3, 4};
    Memtable* original = nullptr;
    {
        MemtableSet first(1, 64u << 10, 128, 0, {}, 0, a);
        original = first.GetMemtables()[0];
        Check(original->Put(key, sizeof key, value, sizeof value, 1) == Memtable::PutResult::kInserted,
              "owner A seed failed");
        MemtableSet second(2, 64u << 10, 128, 0, {}, 0, b);
        for (auto* table : second.GetMemtables())
            Check(table->Put(key, sizeof key, value, sizeof value, 1) == Memtable::PutResult::kInserted,
                  "owner B seed failed");
    }
    Check(a->tables.GetMemoryStats().objects == 1 && a->slabs.HeldBytes() == (1u << 20) &&
          b->tables.GetMemoryStats().objects == 2 && b->slabs.HeldBytes() == (2u << 20),
          "live owners did not retain separate object/slab pools");
    auto* retained = a->tables.Get();
    Check(retained == original && !b->tables.Put(retained) && a->tables.Put(retained),
          "a pooled table crossed its arena owner's lifetime boundary");
    b->tables.SetCapCount(0); b->slabs.SetRetentionCap(0);
    Check(b->tables.GetMemoryStats().objects == 0 && b->slabs.HeldBytes() == 0 &&
          a->tables.GetMemoryStats().objects == 1 && a->slabs.HeldBytes() == (1u << 20),
          "changing owner B's retention changed owner A");
    {
        MemtableSet reused(1, 64u << 10, 128, 0, {}, 0, a);
        Check(reused.GetMemtables()[0] == original && original->GetEntryCount() == 0,
              "same-owner generation did not reuse the empty table");
        Check(original->Put(key, sizeof key, value, sizeof value, 2) == Memtable::PutResult::kInserted,
              "same-owner recycled slab write failed");
        Check(a->slabs.HeldBytes() == 0, "same-owner write did not reuse its slab");
    }
    std::weak_ptr<MemtableRecyclers> lifetime = a;
    auto surviving_set = std::make_unique<MemtableSet>(1, 64u << 10, 128, 0,
        MemtableBudgetController::Reservation{}, 0, a);
    a.reset();
    Check(!lifetime.expired(), "live set lost the recycler borrowed by its arena");
    surviving_set.reset();
    Check(lifetime.expired(), "pooled table formed a recycler ownership cycle");
}
}

extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" int __real_munmap(void*, size_t);
extern "C" void* __wrap_mmap(void* p, size_t n, int prot, int flags, int fd, off_t offset) {
    if (tracking && n == target_bytes && fail_next_map) {
        fail_next_map = false;
        errno = ENOMEM;
        return MAP_FAILED;
    }
    void* result = __real_mmap(p, n, prot, flags, fd, offset);
    if (tracking && n == target_bytes && result != MAP_FAILED) {
        ++maps;
        target_address = result;
    }
    return result;
}
extern "C" int __wrap_munmap(void* p, size_t n) {
    if (tracking && n == target_bytes && p == target_address) ++unmaps;
    return __real_munmap(p, n);
}

int main() {
    try {
        OwnedRecyclers();
        using axiom::Memtable;
        using axiom::MemtableSet;
        using Peer = axiom::MemtableSlotStorageTestPeer;
        constexpr size_t shards = 16;
        constexpr size_t shard_bytes = 4u << 20;
        constexpr size_t rows = 1000;
        auto& pool = axiom::MemtablePool::Instance();
        pool.SetCapCount(0);
        pool.SetCapCount(2);
        std::unique_ptr<Memtable> pooled(new Memtable(64u << 10, 128));
        Check(pool.Put(pooled.get()), "could not seed independent-object pool");
        pooled.release();
        const size_t original_pool_count = pool.GetMemoryStats().objects;

        Memtable independent(shard_bytes, 128, shard_bytes);
        const auto original_memory = independent.GetMemoryUsage();
        target_bytes = original_memory.slot_array * shards;
        axiom::MemtableBudgetController budget(96u << 20, 16u << 20, 4096);
        tracking = true;
        {
            auto reservation = budget.Reserve(shards * shard_bytes);
            MemtableSet set(shards, shard_bytes, 128, shard_bytes, std::move(reservation));
            Check(maps == 1, "bounded set did not use exactly one slot mapping");
            // Payload extents can have the same byte length. Count only fixed
            // structure construction; the writer threads do not touch these
            // test counters. Track the saved mapping again for destruction.
            tracking = false;
            Check(pool.GetMemoryStats().objects == original_pool_count,
                  "set-owned slots consumed independently pooled objects");
            const auto& tables = set.GetMemtables();
            const size_t slots = Peer::Count(independent);
            for (size_t i = 0; i < shards; ++i) {
                Check(Peer::Borrowed(*tables[i]), "shard allocated a second owned lookup array");
                Check(Peer::Count(*tables[i]) == slots, "lookup geometry changed");
                Check(Peer::Data(*tables[i]) == Peer::Data(*tables[0]) + i * slots,
                      "slot spans overlap or have unaccounted padding");
                Check(tables[i]->GetMemoryUsage().slot_array == original_memory.slot_array,
                      "per-shard slot accounting changed");
            }
            Check(set.GetMemoryUsage().slot_array == target_bytes,
                  "set accounting lost or double-counted shared slots");
            Check(set.GetMemoryUsage().BudgetedBytes() <= set.ResidentBudgetBytes(),
                  "fixed set structures exceed the resident reservation");
            std::array<bool, shards> good{};
            std::vector<std::thread> writers;
            for (size_t shard = 0; shard < shards; ++shard) {
                writers.emplace_back([&, shard] {
                    good[shard] = true;
                    for (uint64_t key = 0; key < rows; ++key) {
                        std::array<uint8_t, 64> value{};
                        value.fill(static_cast<uint8_t>(shard + 1));
                        if (tables[shard]->Put(reinterpret_cast<const uint8_t*>(&key), sizeof(key),
                                               value.data(), value.size(), key + 1) !=
                            Memtable::PutResult::kInserted) good[shard] = false;
                    }
                });
            }
            for (auto& writer : writers) writer.join();
            for (size_t shard = 0; shard < shards; ++shard) {
                Check(good[shard], "parallel shard write failed");
                for (uint64_t key = 0; key < rows; ++key) {
                    std::vector<uint8_t> value;
                    uint64_t sequence = 0;
                    Check(tables[shard]->GetWithSeq(reinterpret_cast<const uint8_t*>(&key),
                          sizeof(key), value, sequence), "written key is missing");
                    Check(value == std::vector<uint8_t>(64, static_cast<uint8_t>(shard + 1)) &&
                          sequence == key + 1, "one shard changed another shard's key/value");
                }
                Check(tables[shard]->SnapshotSorted().size() == rows,
                      "borrowed slot snapshot lost records");
            }
            // Reset is legal with the same immutable shape and must not clear
            // a neighboring view. A different shape must fail before mutation.
            bool refused = false;
            try { tables[0]->Reset(shard_bytes / 2, 128, shard_bytes); }
            catch (const std::invalid_argument&) { refused = true; }
            Check(refused && tables[0]->GetEntryCount() == rows,
                  "shape-changing reset modified a set-owned array");
            tables[0]->Reset(shard_bytes, 128, shard_bytes);
            Check(tables[0]->GetEntryCount() == 0 && tables[1]->GetEntryCount() == rows,
                  "reset crossed a slot ownership boundary");
            Check(budget.GetSnapshot().reserved_bytes == shards * shard_bytes,
                  "reservation was returned while slot views remained alive");
            tracking = true;
        }
        Check(unmaps == 1, "shared lookup allocation was not released exactly once");
        Check(pool.GetMemoryStats().objects == original_pool_count,
              "borrowed slot view escaped into the global object pool");
        Check(budget.GetSnapshot().reserved_bytes == 0, "destroyed set retained a reservation");

        fail_next_map = true;
        bool failed = false;
        try {
            auto reservation = budget.Reserve(shards * shard_bytes);
            MemtableSet rejected(shards, shard_bytes, 128, shard_bytes, std::move(reservation));
        } catch (const std::bad_alloc&) { failed = true; }
        Check(failed && !fail_next_map && budget.GetSnapshot().reserved_bytes == 0,
              "allocation refusal leaked a reservation");
        // Mapping succeeds, then the first shard rejects an impossible cap.
        failed = false;
        try {
            auto reservation = budget.Reserve(shards * shard_bytes);
            MemtableSet rejected(shards, shard_bytes, 128, 1, std::move(reservation));
        } catch (const std::invalid_argument&) { failed = true; }
        Check(failed && maps == 2 && unmaps == 2 && budget.GetSnapshot().reserved_bytes == 0,
              "constructor failure leaked shared storage or its reservation");
        tracking = false;

        // Standalone ownership and old unbounded pooling retain resize support.
        independent.Reset(shard_bytes / 2, 128, shard_bytes);
        Check(!Peer::Borrowed(independent) && Peer::Count(independent) < target_bytes / shards / 4,
              "independent memtable lost resizing support");
        { MemtableSet ordinary(2, 64u << 10, 128); }
        Check(pool.GetMemoryStats().objects == 2, "ordinary object pooling changed");
        pool.SetCapCount(0);
        std::cout << "memtable slot ownership, mapping, failure, and budget checks passed\n";
    } catch (const std::exception& error) {
        tracking = false;
        std::cerr << error.what() << '\n';
        return 1;
    }
}
