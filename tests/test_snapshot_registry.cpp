#include "snapshot_registry.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

namespace { std::atomic<bool> fail_next_allocation{false}; }
void* operator new(std::size_t bytes) {
    if (fail_next_allocation.exchange(false)) throw std::bad_alloc();
    if (void* pointer = std::malloc(bytes == 0 ? 1 : bytes)) return pointer;
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::vector<uint64_t> Retained(const axiom::VersionRetention& plan,
                             std::initializer_list<uint64_t> versions) {
    axiom::VersionRetention::Cursor cursor(plan);
    std::vector<uint64_t> result;
    for (uint64_t sequence : versions) if (cursor.Keep(sequence)) result.push_back(sequence);
    return result;
}
void RegistrationAndLifetime() {
    axiom::SnapshotRegistry::Handle survivor;
    {
        axiom::SnapshotRegistry registry, another;
        axiom::WriteSequenceDomain writers;
        axiom::WriteSequenceDomain::Lease snapshot_lease, writer_lease;
        std::atomic<uint64_t> clock{10};
        auto fence = writers.BeginSnapshotBoundary(clock, snapshot_lease);
        // Even a collector which has not seen registration must retain enough
        // history for the boundary being created.
        auto before = registry.Capture(writers, clock);
        Require(Retained(before, {15, 12, 9, 8}) == std::vector<uint64_t>({15, 12, 9}),
                "capture missed the unregistered snapshot fence");
        auto first = registry.Register(fence);
        survivor = first;
        fence.Release();
        auto write = writers.Reserve(clock, writer_lease, 10);
        write.Complete();
        auto second_fence = writers.BeginSnapshotBoundary(clock, snapshot_lease);
        auto second = registry.Register(second_fence);
        second_fence.Release();
        auto later = writers.Reserve(clock, writer_lease, 10);
        later.Complete();
        Require(registry.LiveCount() == 2 && registry.Owns(first) && !another.Owns(first) &&
                first.read_before() == 10 && second.read_before() == 20,
                "snapshot ownership or copied registration is incorrect");
        auto plan = registry.Capture(writers, clock);
        Require(Retained(plan, {29, 25, 19, 15, 9, 8}) == std::vector<uint64_t>({29, 19, 9}),
                "snapshot retention selected the wrong versions");
        Require(!plan.NeedsHistoryForRun(9) && plan.NeedsHistoryForRun(10),
                "head-only flush fast path ignored a snapshot inside the run");
        second = {};
        first = {};
        Require(registry.LiveCount() == 1, "a copied handle failed to retain its registration");
        auto remaining = registry.Capture(writers, clock);
        Require(Retained(remaining, {29, 19, 9, 8}) == std::vector<uint64_t>({29, 9}),
                "released snapshot still retained obsolete history");
    }
    Require(survivor.read_before() == 10, "snapshot did not survive its registry");
    std::thread release([handle = std::move(survivor)]() mutable { handle = {}; });
    release.join();
}
void AllocationFailure() {
    axiom::SnapshotRegistry registry;
    axiom::WriteSequenceDomain writers;
    axiom::WriteSequenceDomain::Lease lease;
    std::atomic<uint64_t> clock{7};
    bool rejected = false;
    {
        auto fence = writers.BeginSnapshotBoundary(clock, lease);
        fail_next_allocation.store(true);
        try { auto unused = registry.Register(fence); }
        catch (const std::bad_alloc&) { rejected = true; }
        fail_next_allocation.store(false);
    }
    Require(rejected && clock == 7 && registry.LiveCount() == 0 &&
            writers.CompletedBefore(clock) == 7, "failed registration leaked a fence or handle");
    auto fence = writers.BeginSnapshotBoundary(clock, lease);
    auto retried = registry.Register(fence);
    fence.Release();
    fail_next_allocation.store(true);
    rejected = false;
    try { auto unused = registry.Capture(writers, clock); }
    catch (const std::bad_alloc&) { rejected = true; }
    fail_next_allocation.store(false);
    Require(rejected && registry.LiveCount() == 1, "failed capture damaged the registry");
    auto plan = registry.Capture(writers, clock);
    Require(Retained(plan, {6, 5}) == std::vector<uint64_t>({6}), "capture retry failed");
}
void ConcurrentCapture() {
    constexpr uint64_t count = 2048;
    axiom::SnapshotRegistry registry;
    axiom::WriteSequenceDomain writers;
    std::atomic<uint64_t> clock{0};
    std::vector<std::atomic<bool>> installed(count);
    for (auto& value : installed) value.store(false);
    std::atomic<bool> finished{false}, failed{false};
    std::mutex handles_mutex;
    std::vector<axiom::SnapshotRegistry::Handle> handles;
    std::thread writer([&] {
        axiom::WriteSequenceDomain::Lease lease;
        for (uint64_t i = 0; i < count; i += 2) {
            if (i % 4 == 0) {
                auto batch = writers.BeginPublication(clock, lease, 2);
                installed[batch.first()].store(true);
                std::this_thread::yield();
                installed[batch.first() + 1].store(true);
                batch.Publish();
            } else {
                auto point = writers.Reserve(clock, lease, 2);
                installed[point.first()].store(true);
                std::this_thread::yield();
                installed[point.first() + 1].store(true);
                point.Complete();
            }
        }
    });
    std::thread snapshots([&] {
        axiom::WriteSequenceDomain::Lease lease;
        for (size_t i = 0; i < 256; ++i) {
            auto fence = writers.BeginSnapshotBoundary(clock, lease);
            auto handle = registry.Register(fence);
            fence.Release();
            for (uint64_t sequence = 0; sequence < handle.read_before(); ++sequence)
                if (!installed[sequence].load()) failed.store(true);
            std::lock_guard<std::mutex> lock(handles_mutex);
            if (handles.size() == 8) handles.erase(handles.begin());
            handles.push_back(std::move(handle));
        }
        finished.store(true);
    });
    do {
        const auto plan = registry.Capture(writers, clock);
        std::vector<axiom::SnapshotRegistry::Handle> observed;
        {
            std::lock_guard<std::mutex> lock(handles_mutex);
            observed = handles;
        }
        // A newer registration can appear after Capture; the unfinished-write
        // bound in that plan must still retain its newest visible sequence.
        axiom::VersionRetention::Cursor cursor(plan);
        for (uint64_t sequence = count; sequence-- > 0;) {
            const bool kept = cursor.Keep(sequence);
            for (const auto& handle : observed)
                if (handle.read_before() != 0 && sequence == handle.read_before() - 1 && !kept)
                    failed.store(true);
        }
    } while (!finished.load());
    snapshots.join();
    writer.join();
    Require(!failed.load() && clock == count, "concurrent snapshot/capture lost visible history");
}
} // namespace

int main() {
    const auto before = axiom::GetTrackedHeapSnapshot().Get(axiom::TrackedHeapTag::kSnapshotReaders);
    try {
        RegistrationAndLifetime();
        AllocationFailure();
        ConcurrentCapture();
        const auto after = axiom::GetTrackedHeapSnapshot().Get(axiom::TrackedHeapTag::kSnapshotReaders);
        Require(after.current_allocations == before.current_allocations &&
                after.current_chunk_bytes == before.current_chunk_bytes,
                "snapshot registry or retention plan leaked tracked memory");
        std::cout << "PASS snapshot boundary retention, concurrent capture, lifetime and allocation failures\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
