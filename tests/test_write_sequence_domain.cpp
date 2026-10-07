#include "write_sequence_domain.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
std::atomic<bool> fail_next_allocation{false};
}
void* operator new(std::size_t bytes) {
    if (fail_next_allocation.exchange(false, std::memory_order_relaxed)) throw std::bad_alloc();
    if (void* pointer = std::malloc(bytes == 0 ? 1 : bytes)) return pointer;
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void ReclamationCoverage() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease first, second;
    auto a = domain.Reserve(clock, first, 3);
    Require(a.first() == 10 && a.end() == 13, "batch reservation is not contiguous");
    auto b = domain.Reserve(clock, second, 2);
    b.Complete();
    Require(domain.CompletedBefore(clock) == 10, "later completion crossed an unfinished range");
    a.Complete();
    Require(domain.CompletedBefore(clock) == 15, "completed suffix still prevents reclamation");
    b.Complete();
    // A lease can be reused, while the previous completed handle still exists.
    auto c = domain.Reserve(clock, first);
    Require(domain.CompletedBefore(clock) == 15, "new reservation was not protected");
    c.Complete();
    Require(domain.CompletedBefore(clock) == 16, "single-write completion failed");
}

void IndependentCompletion() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{0};
    axiom::WriteSequenceDomain::Lease first;
    auto a = domain.Reserve(clock, first, 4);
    std::atomic<bool> completed{false};
    std::thread writer([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto b = domain.Reserve(clock, lease, 3);
        b.Complete();
        completed.store(true, std::memory_order_release);
    });
    writer.join();
    Require(completed.load() && domain.CompletedBefore(clock) == 0,
            "later completion lost the older writer's reclamation protection");
    a.Complete();
    Require(domain.CompletedBefore(clock) == 7,
            "completed older writer still pins reclamation");
}

void PreparedPublication() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease older_lease, batch_lease;
    auto older = domain.Reserve(clock, older_lease);
    auto batch = domain.BeginPublication(clock, batch_lease, 3);
    Require(batch.first() == 11 && batch.end() == 14,
            "prepared publication did not own one contiguous range");
    std::atomic<bool> image_visible{false}, finished{false}, saw_image{false};
    std::thread later([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto point = domain.Reserve(clock, lease);
        saw_image.store(point.first() == 14 && image_visible.load(std::memory_order_acquire));
        point.Complete();
        finished.store(true, std::memory_order_release);
    });
    // Observe reservation, not merely thread start, before checking the gate.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto reserved = [&] {
        return (clock.load() & ~(uint64_t{1} << 63)) == 15;
    };
    while (!reserved() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool reached_gate = reserved();
    const bool escaped = finished.load(std::memory_order_acquire);
    const bool gc_covered = domain.CompletedBefore(clock) == 10;
    image_visible.store(true, std::memory_order_release);
    batch.Publish(); // Must not wait for the older outstanding point writer.
    later.join();
    Require(reached_gate && !escaped, "later write escaped an unpublished batch");
    Require(saw_image.load() && gc_covered && domain.CompletedBefore(clock) == 10,
            "batch publication lost ordering or older-writer GC coverage");
    older.Complete();
    Require(domain.CompletedBefore(clock) == 15, "published batch left the clock fenced");

    // An abandoned still-private publication must release both the flag and
    // its own slot. Reserved but unused sequence numbers remain harmless gaps.
    {
        auto abandoned = domain.BeginPublication(clock, batch_lease, 2);
        Require(abandoned.first() == 15, "unexpected abandoned range");
    }
    auto next = domain.Reserve(clock, older_lease);
    Require(next.first() == 17, "abandoned publication leaked its fence");
    next.Complete();
    Require(domain.CompletedBefore(clock) == 18, "abandoned range still pins GC");
}

void NonblockingReservation() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease batch_lease, point_lease;
    auto batch = domain.BeginPublication(clock, batch_lease, 3);
    const uint64_t before = clock.load();
    auto rejected = domain.TryReserve(clock, point_lease);
    Require(!rejected.valid() && clock.load() == before,
            "nonblocking reservation waited for or modified an unpublished batch");
    Require(domain.CompletedBefore(clock) == 10, "rejected reservation pinned GC");
    batch.Publish();
    auto point = domain.TryReserve(clock, point_lease);
    Require(point.valid() && point.first() == 13, "nonblocking retry failed");
    point.Complete();
    Require(domain.CompletedBefore(clock) == 14, "nonblocking reservation leaked its slot");
}

void SnapshotBoundary() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease older_lease;
    auto older = domain.Reserve(clock, older_lease, 3);
    std::atomic<bool> ready{false}, registered{false}, release{false}, later_done{false};
    std::atomic<uint64_t> bound{UINT64_MAX}, later_sequence{UINT64_MAX};
    std::thread snapshot([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto fence = domain.BeginSnapshotBoundary(clock, lease);
        bound.store(fence.read_before());
        ready.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        registered.store(true, std::memory_order_release);
        fence.Release();
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!(clock.load() >> 63) && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    const bool fenced = (clock.load() >> 63) != 0;
    const bool early_snapshot = ready.load(std::memory_order_acquire);
    std::thread later([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto write = domain.Reserve(clock, lease);
        later_sequence.store(registered.load(std::memory_order_acquire) ? write.first() : UINT64_MAX);
        write.Complete();
        later_done.store(true, std::memory_order_release);
    });
    while ((clock.load() & ~(uint64_t{1} << 63)) < 14 &&
           std::chrono::steady_clock::now() < until) std::this_thread::yield();
    const bool later_reserved = (clock.load() & ~(uint64_t{1} << 63)) == 14;
    const bool escaped = later_done.load(std::memory_order_acquire);
    older.Complete();
    while (!ready.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    const bool drained = ready.load(std::memory_order_acquire);
    const bool protected_bound = domain.CompletedBefore(clock) == 13;
    release.store(true, std::memory_order_release);
    snapshot.join();
    later.join();
    Require(fenced && !early_snapshot && later_reserved && !escaped && drained,
            "snapshot fence did not drain older writes and gate later writes independently");
    Require(bound == 13 && later_sequence == 13 && protected_bound &&
            domain.CompletedBefore(clock) == 14,
            "snapshot consumed a sequence or lost its retention protection");

    axiom::WriteSequenceDomain::Lease snapshot_lease;
    for (uint64_t start : {uint64_t{0}, uint64_t{19}}) {
        clock.store(start);
        {
            auto abandoned = domain.BeginSnapshotBoundary(clock, snapshot_lease);
            Require(abandoned.read_before() == start, "empty snapshot bound is incorrect");
            auto rejected = domain.TryReserve(clock, older_lease);
            Require(!rejected.valid(), "nonblocking writer escaped snapshot fence");
        }
        auto next = domain.Reserve(clock, older_lease);
        Require(next.first() == start, "abandoned snapshot leaked its fence or consumed a sequence");
        next.Complete();
        Require(domain.CompletedBefore(clock) == start + 1, "snapshot leaked its reservation slot");
    }
}

void ConcurrentReclamationCoverage() {
    constexpr size_t writers = 12, iterations = 2000, max_batch = 4;
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{0};
    std::vector<std::atomic<bool>> installed(writers * iterations * max_batch);
    for (auto& flag : installed) flag.store(false, std::memory_order_relaxed);
    std::atomic<bool> start{false}, failed{false};
    std::atomic<size_t> running{writers};
    std::vector<std::thread> threads;
    for (size_t w = 0; w < writers; ++w) threads.emplace_back([&, w] {
        axiom::WriteSequenceDomain::Lease lease;
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        for (size_t i = 0; i < iterations; ++i) {
            const uint64_t count = 1 + (i + w) % max_batch;
            const auto install = [&](auto& reservation) {
                for (uint64_t s = reservation.first(); s < reservation.end(); ++s) {
                    installed[s].store(true, std::memory_order_relaxed);
                    if ((s & 31) == 0) std::this_thread::yield();
                }
            };
            if (w % 4 == 0) {
                auto publication = domain.BeginPublication(clock, lease, count);
                install(publication);
                publication.Publish();
            } else {
                auto reservation = domain.Reserve(clock, lease, count);
                install(reservation);
                reservation.Complete();
            }
        }
        running.fetch_sub(1, std::memory_order_release);
    });
    start.store(true, std::memory_order_release);
    uint64_t checked = 0;
    do {
        const uint64_t before = domain.CompletedBefore(clock);
        // An announcing writer can conservatively return zero. A lower bound
        // need not be monotonic, but it must never pass uninstalled records.
        while (checked < before) {
            if (!installed[checked].load(std::memory_order_relaxed)) failed.store(true);
            ++checked;
        }
        std::this_thread::yield();
    } while (running.load(std::memory_order_acquire) != 0);
    for (auto& thread : threads) thread.join();
    Require(!failed.load(), "reclamation boundary passed an unfinished record");
    Require(domain.CompletedBefore(clock) == clock.load(), "final boundary left a gap");
}

void ReadySnapshotBoundary() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease older_lease, snapshot_lease, batch_lease;
    auto older = domain.Reserve(clock, older_lease);
    {
        auto rejected = domain.BeginSnapshotBoundaryIfReady(clock, snapshot_lease);
        Require(!rejected.ready() && clock.load() == 11,
                "snapshot attempt waited for an older writer or leaked the clock fence");
        // This publication can release a shard needed by the older writer.
        auto batch = domain.BeginPublication(clock, batch_lease, 2);
        Require(batch.first() == 11, "rejected snapshot prevented independent batch publication");
        batch.Publish();
    }
    older.Complete();
    {
        auto snapshot = domain.BeginSnapshotBoundaryIfReady(clock, snapshot_lease);
        Require(snapshot.ready() && snapshot.read_before() == 13,
                "completed earlier writers did not admit a ready snapshot");
        auto later = domain.TryReserve(clock, older_lease);
        Require(!later.valid(), "later writer escaped ready snapshot registration");
    }
    Require(domain.CompletedBefore(clock) == 13 && clock.load() == 13,
            "ready snapshot consumed a sequence or retained its fence");
}

void LeaseLifetime() {
    axiom::WriteSequenceDomain::Lease lease;
    for (uint64_t start : {uint64_t{0}, uint64_t{100}, uint64_t{10000}}) {
        axiom::WriteSequenceDomain domain;
        std::atomic<uint64_t> clock{start};
        auto reservation = domain.Reserve(clock, lease, 2);
        reservation.Complete();
        Require(domain.CompletedBefore(clock) == start + 2,
                "thread-local lease retained another database's state");
    }
}

void RegistrationFailure() {
    axiom::WriteSequenceDomain domain;
    axiom::WriteSequenceDomain::Lease lease;
    std::atomic<uint64_t> clock{7};
    bool rejected = false;
    fail_next_allocation.store(true, std::memory_order_relaxed);
    try { auto unused = domain.Reserve(clock, lease); }
    catch (const std::bad_alloc&) { rejected = true; }
    fail_next_allocation.store(false, std::memory_order_relaxed);
    Require(rejected && clock.load() == 7, "failed registration reserved a sequence");
    // Retry the same thread-local lease, as a later write does after Busy.
    auto retried = domain.Reserve(clock, lease);
    Require(retried.first() == 7 && domain.CompletedBefore(clock) == 7,
            "failed registration left an unusable or unprotected lease");
    retried.Complete();
    Require(domain.CompletedBefore(clock) == 8, "retried registration leaked a slot");
}
}  // namespace

int main() {
    try {
        ReclamationCoverage();
        IndependentCompletion();
        PreparedPublication();
        NonblockingReservation();
        SnapshotBoundary();
        ReadySnapshotBoundary();
        ConcurrentReclamationCoverage();
        LeaseLifetime();
        RegistrationFailure();
        std::cout << "write sequence reclamation coverage OK\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
