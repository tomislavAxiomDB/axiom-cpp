#include "write_sequence_domain.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <future>
#include <string>
#include <time.h>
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

void NonFencingReadBoundary() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease older_lease, cut_lease, later_lease;
    auto older = domain.ReservePrepared(clock, older_lease, 3);
    auto cut = domain.CaptureReadBoundary(clock, cut_lease);
    Require(cut.read_before() == 13 && clock.load() == 13 &&
            domain.IsCurrentReadBoundary(clock, 13),
            "read cut consumed a sequence or fenced the clock");
    std::atomic<bool> entered{false}, drained{false};
    std::thread reader([&] {
        entered.store(true, std::memory_order_release);
        cut.WaitForEarlier(); drained.store(true, std::memory_order_release);
    });
    while (!entered.load(std::memory_order_acquire)) std::this_thread::yield();
    auto later = domain.ReservePrepared(clock, later_lease, 2);
    later.Complete();
    const bool earlier_pending = !drained.load(std::memory_order_acquire);
    const bool independent = later.first() == 13 &&
        !domain.IsCurrentReadBoundary(clock, 13) && domain.CompletedBefore(clock) == 10;
    older.Complete(); reader.join();
    Require(independent, "read cut gated a later owner or lost earlier reclamation coverage");
    Require(earlier_pending && drained.load() && domain.CompletedBefore(clock) == 13,
            "read cut passed an earlier owner or lost registration coverage");
    cut.Release(); cut.Release();
    Require(domain.CompletedBefore(clock) == 15, "released read cut pinned reclamation");
    // Reuse and abandoned boundaries retain no slot or clock ownership.
    { auto abandoned = domain.CaptureReadBoundary(clock, cut_lease); }
    auto reused = domain.Reserve(clock, cut_lease);
    reused.Complete();
    Require(domain.CompletedBefore(clock) == 16, "abandoned read cut leaked its lease");
    // A cut captured during direct atomic publication includes that complete
    // earlier image and drains it; it never clears somebody else's fence.
    auto batch = domain.BeginPublication(clock, older_lease, 2);
    auto pending = domain.CaptureReadBoundary(clock, cut_lease);
    Require(pending.read_before() == 18 && (clock.load() >> 63) != 0,
            "read cut changed an existing publication fence");
    batch.Publish(); pending.WaitForEarlier(); pending.Release();
    Require(clock.load() == 18 && domain.CompletedBefore(clock) == 18,
            "read cut during publication lost its completed interval");
}

void IndependentReadCuts() {
    using namespace std::chrono_literals;
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease first_reader, writer;
    auto held = domain.CaptureReadBoundary(clock, first_reader);
    auto published = domain.ReservePrepared(clock, writer, 1);
    published.Complete();
    auto next = std::async(std::launch::async, [&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto cut = domain.CaptureReadBoundary(clock, lease);
        cut.WaitForEarlier();
        return cut.read_before();
    });
    const bool independent = next.wait_for(250ms) == std::future_status::ready;
    const bool retained = domain.CompletedBefore(clock) == 10;
    held.Release();
    const auto bound = next.get();
    Require(independent && retained && bound == 11 && domain.CompletedBefore(clock) == 11,
            "later snapshot waited for a reader or lost its reclamation protection");
    // Reusing a read lease for a writer must restore completion ordering.
    auto older = domain.Reserve(clock, first_reader);
    std::promise<void> captured;
    auto waiting = std::async(std::launch::async, [&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto cut = domain.CaptureReadBoundary(clock, lease);
        captured.set_value();
        cut.WaitForEarlier();
        return cut.read_before();
    });
    captured.get_future().wait();
    const bool waited = waiting.wait_for(250ms) != std::future_status::ready;
    older.Complete();
    const auto later_bound = waiting.get();
    Require(waited && later_bound == 12 && domain.CompletedBefore(clock) == 12,
            "reused read lease let an unfinished writer escape the snapshot cut");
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
            } else if (w % 4 == 1) {
                auto reservation = domain.ReservePrepared(clock, lease, count);
                install(reservation);
                reservation.Complete();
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
    axiom::WriteSequenceDomain::Lease snapshot_lease;
    do {
        // Exercise successive fence activation/completion while ordinary and
        // prepared intervals sleep behind prior cuts. A later cut must wake
        // the earlier interval it needs, rather than waiting on a sleeper.
        auto snapshot = domain.BeginSnapshotBoundaryIfReady(clock, snapshot_lease);
        const uint64_t before = snapshot.ready() ? snapshot.read_before()
                                                : domain.CompletedBefore(clock);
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

void PreparedSnapshotBoundary() {
    axiom::WriteSequenceDomain domain;
    std::atomic<uint64_t> clock{10};
    axiom::WriteSequenceDomain::Lease older_lease;
    auto older = domain.ReservePrepared(clock, older_lease, 3);
    Require(domain.CompletedBefore(clock) == 10, "prepared marker escaped reclamation coverage");
    std::atomic<bool> ready{false}, returned{false}, release{false}, later_done{false};
    std::atomic<uint64_t> bound{UINT64_MAX}, later_first{UINT64_MAX};
    std::thread snapshot([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto fence = domain.BeginSnapshotBoundaryIfReady(clock, lease);
        if (fence.ready()) { bound.store(fence.read_before()); ready.store(true); }
        returned.store(true);
        while (!release.load()) std::this_thread::yield();
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!(clock.load() >> 63) && !returned.load() &&
           std::chrono::steady_clock::now() < until) std::this_thread::yield();
    const bool fenced = (clock.load() >> 63) != 0 && !returned.load();
    // Always join before reporting a dependency failure.
    if (!fenced) {
        older.Complete(); release.store(true); snapshot.join();
        Require(false, "prepared publisher incorrectly declined the fast snapshot cut");
    }
    axiom::WriteSequenceDomain::Lease rejected_lease;
    auto rejected = domain.TryReservePrepared(clock, rejected_lease, 2);
    const bool no_wait = !rejected.valid();
    std::thread later([&] {
        axiom::WriteSequenceDomain::Lease lease;
        auto image = domain.ReservePrepared(clock, lease, 2);
        later_first.store(image.first()); image.Complete(); later_done.store(true);
    });
    while ((clock.load() & ~(uint64_t{1} << 63)) != 15 &&
           std::chrono::steady_clock::now() < until) std::this_thread::yield();
    const bool later_fenced = (clock.load() & ~(uint64_t{1} << 63)) == 15 && !later_done.load();
    older.Complete();
    while (!returned.load() && std::chrono::steady_clock::now() < until) std::this_thread::yield();
    const bool complete_cut = ready.load() && bound.load() == 13 &&
                              domain.CompletedBefore(clock) == 13 && !later_done.load();
    release.store(true); snapshot.join(); later.join();
    Require(no_wait && later_fenced && complete_cut && later_first.load() == 13 &&
            domain.CompletedBefore(clock) == 15 && clock.load() == 15,
            "prepared snapshot lost its complete cut, no-wait refusal or later-write fence");
    // Reusing a formerly prepared lease for an unsafe writer must not retain
    // its ready marker and wait for a shard under the snapshot fence.
    auto unsafe = domain.Reserve(clock, older_lease);
    axiom::WriteSequenceDomain::Lease snapshot_lease;
    auto fallback = domain.BeginSnapshotBoundaryIfReady(clock, snapshot_lease);
    const bool released = !fallback.ready() && !(clock.load() >> 63);
    unsafe.Complete();
    Require(released && domain.CompletedBefore(clock) == 16,
            "prepared lease reuse marked an unsafe writer ready or leaked its fence");
}

void PreparedSequenceLimit() {
    axiom::WriteSequenceDomain domain;
    constexpr uint64_t limit = ~(uint64_t{1} << 63);
    std::atomic<uint64_t> clock{limit - 1};
    axiom::WriteSequenceDomain::Lease lease;
    auto last = domain.ReservePrepared(clock, lease, 1);
    Require(last.first() == limit - 1 && last.end() == limit &&
            domain.CompletedBefore(clock) == limit - 1,
            "largest prepared first sequence collided with idle marker");
    last.Complete();
    bool rejected = false;
    try { auto overflow = domain.ReservePrepared(clock, lease, 1); }
    catch (const std::overflow_error&) { rejected = true; }
    auto no_wait = domain.TryReservePrepared(clock, lease, 1);
    Require(rejected && !no_wait.valid() && clock.load() == limit &&
            domain.CompletedBefore(clock) == limit,
            "prepared overflow changed the clock or retained a live marker");
    clock.store(7);
    auto retried = domain.ReservePrepared(clock, lease, 2); retried.Complete();
    Require(domain.CompletedBefore(clock) == 9, "prepared overflow left an unusable lease");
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

void FencedWriterSleeps() {
    for (bool prepared : {false, true}) {
        axiom::WriteSequenceDomain domain;
        std::atomic<uint64_t> clock{10};
        axiom::WriteSequenceDomain::Lease snapshot_lease;
        auto fence = domain.BeginSnapshotBoundary(clock, snapshot_lease);
        std::atomic<bool> finished{false};
        std::exception_ptr failure;
        uint64_t cpu_ns = 0, elapsed_ns = 0;
        std::thread writer([&] {
            try {
                axiom::WriteSequenceDomain::Lease lease;
                timespec cpu_start{}, cpu_end{};
                Require(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_start) == 0,
                        "cannot measure fenced writer CPU time");
                const auto start = std::chrono::steady_clock::now();
                auto write = prepared ? domain.ReservePrepared(clock, lease, 1)
                                      : domain.Reserve(clock, lease);
                write.Complete();
                elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start).count();
                Require(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_end) == 0,
                        "cannot measure resumed writer CPU time");
                cpu_ns = (cpu_end.tv_sec - cpu_start.tv_sec) * uint64_t{1000000000} +
                         cpu_end.tv_nsec - cpu_start.tv_nsec;
                finished.store(true);
            } catch (...) { failure = std::current_exception(); }
        });
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((clock.load() & ~(uint64_t{1} << 63)) != 11 &&
               std::chrono::steady_clock::now() < until) std::this_thread::yield();
        const bool reserved = (clock.load() & ~(uint64_t{1} << 63)) == 11;
        // Bounded test interval, not an engine capacity or benchmark setting.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const bool covered = domain.CompletedBefore(clock) == 10 && !finished.load();
        fence.Release();
        writer.join();
        if (failure) std::rethrow_exception(failure);
        Require(reserved && covered && finished.load() && clock.load() == 11 &&
                domain.CompletedBefore(clock) == 11,
                "sleeping fenced writer escaped, lost coverage or failed to resume");
        std::cout << "fenced writer prepared=" << prepared << " elapsed_ns=" << elapsed_ns
                  << " cpu_ns=" << cpu_ns << '\n';
        Require(cpu_ns < elapsed_ns / 2, "fenced writer consumed busy CPU while blocked");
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

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--fenced-sleep-only") {
            FencedWriterSleeps();
            return 0;
        }
        FencedWriterSleeps();
        ReclamationCoverage();
        IndependentCompletion();
        PreparedPublication();
        NonblockingReservation();
        SnapshotBoundary();
        ReadySnapshotBoundary();
        PreparedSnapshotBoundary();
        PreparedSequenceLimit();
        NonFencingReadBoundary();
        IndependentReadCuts();
        ConcurrentReclamationCoverage();
        LeaseLifetime();
        RegistrationFailure();
        std::cout << "write sequence reclamation coverage OK\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
