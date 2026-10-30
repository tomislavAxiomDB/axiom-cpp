#include "transaction_lock_manager.h"
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
#include <unordered_map>

namespace {
thread_local size_t fail_allocation = SIZE_MAX;
thread_local size_t allocation_count = 0;
struct Pause {
    std::promise<void>& reached;
    std::shared_future<void> release;
    void Wait() { reached.set_value(); release.wait(); }
};
thread_local Pause* pause_allocation = nullptr;
thread_local Pause* pause_reclamation = nullptr;
thread_local void* reclamation_target = nullptr;
}
void* operator new(std::size_t size) {
    ++allocation_count;
    if (pause_allocation) {
        auto* pause = pause_allocation; pause_allocation = nullptr;
        pause->Wait();
    }
    if (fail_allocation != SIZE_MAX && fail_allocation-- == 0) {
        fail_allocation = SIZE_MAX;
        throw std::bad_alloc();
    }
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept {
    if (pause_reclamation && memory == reclamation_target) {
        auto* pause = pause_reclamation; pause_reclamation = nullptr;
        pause->Wait();
    }
    std::free(memory);
}
void operator delete(void* memory, std::size_t) noexcept { ::operator delete(memory); }

namespace axiom {
struct TransactionLockManagerTestPeer {
    static size_t Bucket(const TransactionLockManager& locks, Slice key) {
        return locks.Index(std::hash<std::string_view>{}(key.view()));
    }
    static void Rehash(TransactionLockManager& locks) {
        const auto status = locks.Grow(locks.chain_count_ + 1);
        if (!status.ok()) throw std::runtime_error(status.ToString());
    }
    static bool NextInsertGrows(const TransactionLockManager& locks) {
        return locks.indexed_keys_.load() + 1 > locks.chain_count_;
    }
    static void* OwnedBytes(const TransactionLockManager& locks, Slice key) {
        const auto probe = TransactionLockManager::Key::View(key);
        auto& chain = locks.chains_[locks.Index(probe.hash)];
        return const_cast<char*>(TransactionLockManager::Find(chain, probe)->key.bytes.data());
    }
    struct Guard {
        std::shared_lock<std::shared_mutex> layout;
        std::unique_lock<std::mutex> chain;
        Guard(TransactionLockManager& locks, Slice key)
            : layout(locks.layout_mutex_), chain(locks.chains_[Bucket(locks, key)].mutex) {}
    };
    static Guard HoldChain(TransactionLockManager& locks, Slice key) {
        return Guard(locks, key);
    }
};
}

namespace {
using Manager = axiom::TransactionLockManager;
using Request = Manager::Request;
using namespace std::chrono_literals;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Ok(axiom::Status status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void WaitForWaiter(Manager& locks) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!locks.GetStats().waiters && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(locks.GetStats().waiters != 0, "wait edge was not published");
}
struct Wake { Manager& locks; ~Wake() { locks.Close(); } };
void KeysAndRanges() {
    Manager locks;
    const auto a = locks.Register(), b = locks.Register();
    const Request key{"middle", {}, false}, range{"a", "z", true}, boundary{"z", {}, false};
    Ok(locks.Acquire(a, &key, 1, 0ms));
    Ok(locks.Acquire(a, &key, 1, 0ms));
    Require(locks.GetStats().keys == 1, "reentrant lock duplicated key state");
    Require(locks.Acquire(b, &key, 1, 0ms, true).IsBusy(), "no-wait ignored lock owner");
    Require(locks.Acquire(b, &range, 1, 0ms).IsTimedOut(), "range failed to conflict with point lock");
    Ok(locks.Acquire(b, &boundary, 1, 0ms));
    Require(locks.GetStats().ranges == 0 && locks.GetStats().keys == 2, "failed request retained locks");
    locks.Release(a);
    Ok(locks.Acquire(b, &range, 1, 0ms));
    const auto c = locks.Register();
    Require(locks.Acquire(c, &key, 1, 0ms).IsTimedOut(), "point escaped range lock");
    locks.Release(b); locks.Release(c);
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0 && locks.GetStats().ranges == 0,
            "released lock memory remained indexed");
}
void DeadlockAndWake() {
    Manager locks;
    const auto a = locks.Register(), b = locks.Register();
    const Request first{"a", {}, false}, second{"b", {}, false};
    Ok(locks.Acquire(a, &first, 1, 0ms)); Ok(locks.Acquire(b, &second, 1, 0ms));
    auto waiting = std::async(std::launch::async, [&] { return locks.Acquire(a, &second, 1, 5s); });
    Wake wake{locks};
    WaitForWaiter(locks);
    const auto deadlock = locks.Acquire(b, &first, 1, 5s);
    Require(deadlock.code() == axiom::Status::Code::kAborted, "wait cycle was not detected");
    locks.Release(b); Ok(waiting.get()); locks.Release(a);
    Require(locks.GetStats().owners == 0 && locks.GetStats().waiters == 0, "wait graph survived owner release");
}
void Shutdown() {
    Manager locks;
    const auto a = locks.Register(), b = locks.Register();
    const Request key{"held", {}, false}; Ok(locks.Acquire(a, &key, 1, 0ms));
    auto waiting = std::async(std::launch::async, [&] { return locks.Acquire(b, &key, 1, 5s); });
    Wake wake{locks}; WaitForWaiter(locks); locks.Close();
    Require(waiting.get().code() == axiom::Status::Code::kShutdownInProgress && locks.Register() == 0,
            "close failed to wake/refuse lock owners");
    locks.Release(a); locks.Release(b);
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0, "close left lock state");
}
void TemporaryOwners() {
    Manager locks;
    const std::string binary("key\0suffix", 10);
    const Request key{binary, {}, false}, other{"independent", {}, false};
    Manager::OwnerId first = 0, failed = 99, independent = 0;
    Ok(locks.RegisterAndAcquire(&first, &key, 1, 0ms));
    Require(first != 0 && locks.GetStats().owners == 1, "temporary owner did not acquire its key");
    Require(locks.RegisterAndAcquire(&failed, &key, 1, 0ms, true).IsBusy() && failed == 0,
            "conflicting temporary owner escaped a failed acquire");
    Require(locks.GetStats().owners == 1 && locks.GetStats().keys == 1,
            "failed temporary acquisition retained state");
    Require(locks.RegisterAndAcquire(&failed, &key, 1, 0ms).IsTimedOut() && failed == 0,
            "timed-out temporary owner retained its identity");
    auto waiting = std::async(std::launch::async, [&] {
        Manager::OwnerId acquired = 0;
        const auto status = locks.RegisterAndAcquire(&acquired, &key, 1, 5s);
        if (status.ok()) locks.Release(acquired);
        return status;
    });
    Wake wake{locks}; WaitForWaiter(locks);
    Ok(locks.RegisterAndAcquire(&independent, &other, 1, 0ms));
    locks.Release(independent); locks.Release(first); Ok(waiting.get());
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0,
            "completed temporary owners retained key state");
    Ok(locks.RegisterAndAcquire(&first, &key, 1, 0ms));
    auto shutting_down = std::async(std::launch::async, [&] {
        Manager::OwnerId acquired = 99;
        const auto status = locks.RegisterAndAcquire(&acquired, &key, 1, 5s);
        Require(acquired == 0, "shutdown exposed an unacquired temporary owner");
        return status;
    });
    WaitForWaiter(locks); locks.Close();
    Require(shutting_down.get().code() == axiom::Status::Code::kShutdownInProgress,
            "shutdown failed to wake a temporary owner");
    locks.Release(first);
    Require(locks.GetStats().owners == 0 && locks.GetStats().waiters == 0,
            "shutdown left temporary owner or wait edges");
}
void IndexGrowthAndCollisions() {
    Manager locks;
    const auto a = locks.Register(), b = locks.Register();
    std::vector<std::string> bytes{"", std::string("\0", 1), "short",
                                 std::string("short\0tail", 10), std::string(200, 'x')};
    for (const auto& key : bytes) {
        std::string caller_bytes = key;
        const Request borrowed{caller_bytes, {}, false};
        Ok(locks.Acquire(a, &borrowed, 1, 0ms));
        caller_bytes.assign("caller storage changed");
        const Request request{key, {}, false};
        axiom::TransactionLockManagerTestPeer::Rehash(locks);
        Require(locks.Acquire(b, &request, 1, 0ms, true).IsBusy(),
                "index growth lost exact-key ownership");
    }
    // Derive colliding hash slots from the actual current index; there is no
    // test hash mode or changed production hash/capacity configuration.
    std::unordered_map<size_t, std::string> slots;
    std::string first, second;
    for (size_t n = 0;; ++n) {
        auto key = "collision-" + std::to_string(n);
        const auto bucket = axiom::TransactionLockManagerTestPeer::Bucket(locks, key);
        const auto inserted = slots.emplace(bucket, key);
        if (!inserted.second) { first = inserted.first->second; second = key; break; }
    }
    const Request one{first, {}, false}, two{second, {}, false};
    Ok(locks.Acquire(a, &one, 1, 0ms));
    Ok(locks.Acquire(b, &two, 1, 0ms, true));
    Require(locks.Acquire(b, &one, 1, 0ms, true).IsBusy(),
            "hash collision erased the real key owner");
    const Request range{axiom::Slice("", 0), "z", true}, edge{"z", {}, false};
    Require(locks.Acquire(b, &range, 1, 0ms, true).IsBusy(),
            "range missed unordered live point locks");
    locks.Release(a); // Stored node pointers must survive every rehash above.
    Ok(locks.Acquire(b, &range, 1, 0ms));
    const auto c = locks.Register(); Ok(locks.Acquire(c, &edge, 1, 0ms));
    for (auto& key : bytes) key.assign("caller storage changed");
    Require(locks.Acquire(c, &one, 1, 0ms, true).IsBusy(), "point escaped acquired range");
    locks.Release(b); locks.Release(c);
    Require(locks.GetStats().keys == 0 && locks.GetStats().owners == 0,
            "rehash invalidated owner release references");
}
void PreparationFailure() {
    Manager locks;
    const std::string binary("binary\0lock-with-owned-long-key-bytes", 35);
    const Request requests[]{{"point", {}, false}, {binary, {}, false},
                             {"range-a", "range-z", true}, {"point", {}, false}};
    const auto existing = locks.Register();
    const Request anchor{"anchor", {}, false};
    Ok(locks.Acquire(existing, &anchor, 1, 0ms));
    for (size_t key = 0; !axiom::TransactionLockManagerTestPeer::NextInsertGrows(locks); ++key) {
        const auto bytes = "anchor-" + std::to_string(key);
        const Request request{bytes, {}, false};
        Ok(locks.Acquire(existing, &request, 1, 0ms));
    }
    const auto original_keys = locks.GetStats().keys;
    for (size_t allocation = 0;; ++allocation) {
        Manager::OwnerId id = 99;
        fail_allocation = allocation;
        const auto status = locks.RegisterAndAcquire(&id, requests, std::size(requests), 0ms);
        fail_allocation = SIZE_MAX;
        if (status.ok()) {
            Require(id != 0 && locks.GetStats().keys == original_keys + 2 && locks.GetStats().ranges == 1,
                    "prepared duplicate keys or ranges were installed incorrectly");
            locks.Release(id);
            break;
        }
        Require(status.IsBusy() && id == 0, "allocation failure exposed a temporary owner");
        const auto stats = locks.GetStats();
        Require(stats.owners == 1 && stats.keys == original_keys && stats.ranges == 0,
                "failed preparation changed previously acquired ownership");
    }
    for (size_t allocation = 0;; ++allocation) {
        fail_allocation = allocation;
        const auto status = locks.Acquire(existing, requests, std::size(requests), 0ms);
        fail_allocation = SIZE_MAX;
        if (status.ok()) break;
        Require(status.IsBusy() && locks.GetStats().owners == 1 &&
                locks.GetStats().keys == original_keys && locks.GetStats().ranges == 0,
                "failed persistent acquisition changed earlier locks or retained a prefix");
    }
    locks.Release(existing);
}
void AllocationAndReclamationOverlap() {
    Manager locks;
    const std::string bytes(200, 'x');
    const Request slow{bytes, {}, false}, fast{"independent", {}, false};
    Manager::OwnerId owner = 0;
    {
        std::promise<void> reached, release;
        auto arrived = reached.get_future(); Pause pause{reached, release.get_future().share()};
        auto preparing = std::async(std::launch::async, [&] {
            pause_allocation = &pause;
            auto status = locks.RegisterAndAcquire(&owner, &slow, 1, 0ms);
            pause_allocation = nullptr;
            return status;
        });
        const bool paused = arrived.wait_for(5s) == std::future_status::ready;
        auto independent = std::async(std::launch::async, [&] {
            Manager::OwnerId id = 0;
            auto status = locks.RegisterAndAcquire(&id, &fast, 1, 0ms);
            if (status.ok()) locks.Release(id);
            return status;
        });
        const bool overlapped = independent.wait_for(5s) == std::future_status::ready;
        release.set_value(); // Always drain test-owned dependencies before asserting.
        Ok(preparing.get()); Ok(independent.get());
        Require(paused && overlapped, "key allocation blocked independent lock ownership");
    }
    {
        void* owned = axiom::TransactionLockManagerTestPeer::OwnedBytes(locks, bytes);
        std::promise<void> reached, release;
        auto arrived = reached.get_future(); Pause pause{reached, release.get_future().share()};
        auto reclaiming = std::async(std::launch::async, [&] {
            reclamation_target = owned; pause_reclamation = &pause;
            locks.Release(owner);
            pause_reclamation = nullptr; reclamation_target = nullptr;
        });
        const bool paused = arrived.wait_for(5s) == std::future_status::ready;
        auto independent = std::async(std::launch::async, [&] {
            Manager::OwnerId id = 0;
            // The exact same key must already be available while its former
            // owned bytes are paused in the allocator's free operation.
            auto status = locks.RegisterAndAcquire(&id, &slow, 1, 0ms, true);
            if (status.ok()) locks.Release(id);
            return status;
        });
        const bool overlapped = independent.wait_for(5s) == std::future_status::ready;
        release.set_value(); reclaiming.get(); Ok(independent.get());
        Require(paused && overlapped, "key reclamation blocked new exact-key ownership");
    }
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0,
            "overlapped allocation/reclamation retained ownership");
}
void IndependentIndexChains() {
    Manager locks;
    // Use the actual dynamically grown index to choose colliding/independent
    // chains. Its capacity is not a benchmark setting or a test hash override.
    axiom::TransactionLockManagerTestPeer::Rehash(locks);
    const std::string slow = "held-index-chain";
    std::string fast;
    for (size_t n = 0;; ++n) {
        fast = "independent-index-chain-" + std::to_string(n);
        if (axiom::TransactionLockManagerTestPeer::Bucket(locks, slow) !=
            axiom::TransactionLockManagerTestPeer::Bucket(locks, fast)) break;
    }
    const Request slow_key{slow, {}, false}, fast_key{fast, {}, false};
    std::future<axiom::Status> blocked, independent;
    bool independent_completed = false, blocked_waited = false;
    {
        auto held = axiom::TransactionLockManagerTestPeer::HoldChain(locks, slow);
        std::promise<void> started;
        auto arrived = started.get_future();
        blocked = std::async(std::launch::async, [&] {
            started.set_value();
            Manager::OwnerId owner = 0;
            auto status = locks.RegisterAndAcquire(&owner, &slow_key, 1, 0ms);
            if (status.ok()) locks.Release(owner);
            return status;
        });
        arrived.wait();
        independent = std::async(std::launch::async, [&] {
            Manager::OwnerId owner = 0;
            auto status = locks.RegisterAndAcquire(&owner, &fast_key, 1, 0ms);
            if (status.ok()) locks.Release(owner);
            return status;
        });
        independent_completed = independent.wait_for(5s) == std::future_status::ready;
        blocked_waited = blocked.wait_for(0ms) != std::future_status::ready;
    }
    Ok(blocked.get()); Ok(independent.get());
    Require(independent_completed && blocked_waited,
            "one guarded index chain blocked unrelated ownership bookkeeping");
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0,
            "independent index-chain operations retained ownership");
}
void AtomicRequestsAndEndedOwner() {
    Manager locks;
    const auto a = locks.Register(), b = locks.Register(), c = locks.Register();
    const Request held{"held", {}, false};
    const Request batch[]{{"new-point", {}, false}, {"held", {}, false}, {"range-a", "range-z", true}};
    Ok(locks.Acquire(a, &held, 1, 0ms));
    Require(locks.Acquire(b, batch, std::size(batch), 0ms, true).IsBusy(),
            "conflicting atomic request unexpectedly succeeded");
    const Request point{"new-point", {}, false}, range_point{"range-middle", {}, false};
    Ok(locks.Acquire(c, &point, 1, 0ms, true));
    Ok(locks.Acquire(c, &range_point, 1, 0ms, true));
    Require(locks.GetStats().keys == 3 && locks.GetStats().ranges == 0,
            "failed multi-key/range request installed a prefix");
    auto waiting = std::async(std::launch::async, [&] { return locks.Acquire(b, &held, 1, 5s); });
    Wake wake{locks}; WaitForWaiter(locks);
    locks.Release(b);
    Require(waiting.get().code() == axiom::Status::Code::kAborted,
            "ended owner left an acquisition sleeping or installed ownership");
    locks.Release(a); locks.Release(c);
    Require(locks.GetStats().owners == 0 && locks.GetStats().keys == 0,
            "ended acquisition retained owner state");
}
void BatchedTemporaryOwnership() {
    Manager locks;
    std::vector<std::string> keys;
    for (size_t i = 0; i < 4096; ++i) keys.push_back("long-exact-owned-lock-key-" + std::to_string(i));
    std::vector<Request> requests;
    for (const auto& key : keys) requests.push_back({key, {}, false});
    Manager::OwnerId owner = 0;
    const auto before = allocation_count;
    Ok(locks.RegisterAndAcquire(&owner, requests.data(), requests.size(), 0ms));
    const auto allocated = allocation_count - before;
    Require(allocated < keys.size() / 16, "temporary ownership still allocates per key");
    for (auto& key : keys) key.assign("caller bytes were released");
    // An owner created in bulk still supports incremental/reentrant Acquire.
    const Request old{"long-exact-owned-lock-key-17", {}, false}, added{"later-key", {}, false};
    Ok(locks.Acquire(owner, &old, 1, 0ms)); Ok(locks.Acquire(owner, &added, 1, 0ms));
    const auto other = locks.Register();
    Require(locks.Acquire(other, &old, 1, 0ms, true).IsBusy() &&
            locks.Acquire(other, &added, 1, 0ms, true).IsBusy(), "batch or incremental owned bytes escaped");
    axiom::TransactionLockManagerTestPeer::Rehash(locks);
    Require(locks.GetStats().keys == requests.size() + 1, "reentrant batched ownership grew");
    locks.Release(owner); locks.Release(other);
    Require(locks.GetStats().keys == 0 && locks.GetStats().owners == 0, "batched owner leaked");
    std::cout << "4096 locks: " << allocated << " preparation allocations\n";
}
void ConcurrentGrowthAndRelease() {
    Manager locks;
    const std::vector<std::string> names{"a", "b", "c", "d", "e", "f", "g", "h"};
    std::promise<void> start;
    const auto ready = start.get_future().share();
    std::vector<std::future<void>> workers;
    std::atomic<bool> occupied{false};
    std::atomic<size_t> commits{0};
    for (const auto& name : names) workers.push_back(std::async(std::launch::async, [&, name] {
        ready.wait();
        for (size_t round = 0; round < 200; ++round) {
            std::vector<std::string> bytes;
            // Vary actual live ownership to exercise directory migration while
            // other threads acquire and release stable node references.
            for (size_t key = 0; key <= round % names.size(); ++key)
                bytes.push_back(name + "-" + std::to_string(key));
            std::vector<Request> requests;
            for (const auto& key : bytes) requests.push_back({key, {}, false});
            requests.push_back({"shared-exact-key", {}, false});
            Manager::OwnerId owner = 0;
            const auto status = locks.RegisterAndAcquire(&owner, requests.data(), requests.size(), 5s);
            Ok(status);
            Require(!occupied.exchange(true), "exact-key ownership overlapped across concurrent owners");
            std::this_thread::yield();
            Require(occupied.exchange(false), "exact-key ownership disappeared before release");
            ++commits;
            locks.Release(owner);
        }
    }));
    start.set_value();
    Wake wake{locks};
    for (auto& worker : workers) worker.get();
    Require(commits == names.size() * 200 && locks.GetStats().owners == 0 &&
            locks.GetStats().keys == 0 && locks.GetStats().waiters == 0,
            "concurrent migration/release lost operations or retained ownership");
}
}
int main() {
    try {
        KeysAndRanges(); DeadlockAndWake(); Shutdown(); TemporaryOwners();
        IndexGrowthAndCollisions(); PreparationFailure(); AllocationAndReclamationOverlap();
        IndependentIndexChains(); AtomicRequestsAndEndedOwner();
        BatchedTemporaryOwnership(); ConcurrentGrowthAndRelease();
        std::cout << "PASS point/range locks, timeouts, deadlock graph, shutdown and reclamation\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
