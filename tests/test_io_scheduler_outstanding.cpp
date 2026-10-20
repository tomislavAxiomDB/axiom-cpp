// Pressure admission invariants: independent work can issue, replenishment is
// bounded behind every positive-pressure pipeline, with transfer-size accounting
// and exact lifetime of the unfinished cohort.
#include "io_account.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
using axiom::IoAccount;
using axiom::IoScheduler;
using axiom::PressureIoGate;
using Ticket = IoScheduler::Ticket;
constexpr size_t kUnit = 4096;

void Check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

template <class Predicate>
bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::yield();
    }
    return true;
}

struct Fixture {
    IoScheduler scheduler{0, 256, IoScheduler::Mode::kPressure};
    std::atomic<size_t> sets{0};
    std::atomic<uint32_t> tier{75};
    Fixture() {
        scheduler.RegisterPressurePipeline(&sets, 4, &tier);
        scheduler.SetCallersInside(96);
    }
    ~Fixture() { scheduler.UnregisterPressurePipeline(&sets); }
    void Drained() {
        const auto stats = scheduler.GetStats();
        for (size_t i = 0; i < IoAccount::kNumClasses; ++i) {
            Check(stats.pr_outstanding[i] == 0, "outstanding requests leaked");
            Check(stats.pr_inflight[i] == 0, "admitted requests leaked");
        }
    }
};

void ThinMaintenanceDoesNotCapCallers() {
    Fixture f;
    auto& s = f.scheduler;
    s.SetFoldRelief(0.375);
    const Ticket held = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit);
    std::atomic<size_t> reached{0};
    std::atomic<bool> release{false};
    std::thread caller([&] {
        std::vector<Ticket> tickets;
        // No completions yet: independent callers must reach execution even
        // while maintenance has only one request to offer.
        for (size_t i = 0; i < 96; ++i) {
            const bool scan = i % 2;
            tickets.push_back(s.Acquire(scan ? IoAccount::kScanRead : IoAccount::kGetRead,
                                       (scan ? 5 : 1) * kUnit, scan ? 5 : 1));
            reached.fetch_add(1);
        }
        while (!release.load()) std::this_thread::yield();
        for (const auto& ticket : tickets) s.Complete(ticket, 1000, kUnit);
    });
    const bool concurrent = Until([&] { return reached.load() == 96; });
    s.Complete(held, 1000, 16 * kUnit);
    release.store(true);
    caller.join();
    Check(concurrent, "thin maintenance imposed a small caller occupancy cap");
    f.Drained();
}

void CallerKindsDoNotCompete() {
    Fixture f;
    auto& s = f.scheduler;
    s.SetFoldRelief(0.5);  // Fold planning alone is not admitted device work.
    std::vector<Ticket> held;
    for (size_t i = 0; i < 96; ++i)
        held.push_back(s.Acquire(i % 2 ? IoAccount::kGetRead : IoAccount::kScanRead,
                                 kUnit));
    for (const auto& ticket : held) s.Complete(ticket, 1000, kUnit);
    f.Drained();
}

void HeldWorkBoundsReplenishment() {
    Fixture f;
    auto& s = f.scheduler;
    const Ticket held = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit);
    std::atomic<bool> done{false};
    std::atomic<size_t> completed{0};
    std::thread caller([&] {
        for (size_t i = 0; i < 10000; ++i) {
            const auto ticket = s.Acquire(IoAccount::kScanRead, 4 * kUnit, 4);
            s.Complete(ticket, 1000, 4 * kUnit);
            completed.fetch_add(1);
        }
        done.store(true);
    });
    Check(Until([&] {
        return done.load() || s.GetStats().classes[IoAccount::kScanRead].queued != 0;
    }), "replenishment neither completed nor reached admission");
    Check(!done.load(), "callers replenished indefinitely past held maintenance");
    Check(completed.load() != 0, "maintenance prevented all independent caller work");
    // Wake once without changing eligibility. This proves an actual sleep was
    // recorded, rather than racing the interval before the first predicate.
    s.SetCallersInside(96);
    Check(Until([&] {
        return s.GetStats().pr_blocked_ns[IoAccount::kScanRead]
                                      [PressureIoGate::kMergeWrite] > 0;
    }), "actual admission sleep was not attributed");
    // A blocked replenisher cannot block completion or buffer-credit return.
    s.Complete(held, 1000, 16 * kUnit);
    Check(Until([&] { return done.load(); }), "cohort completion did not release callers");
    caller.join();
    const auto stats = s.GetStats();
    Check(stats.pr_blocked_ns[IoAccount::kScanRead][PressureIoGate::kMergeWrite] > 0,
          "held write was not identified as the admission dependency");
    Check(stats.pr_blocked_ns[IoAccount::kScanRead][PressureIoGate::kMergeRead] == 0,
          "admission wait was attributed to an unrelated pipeline");
    f.Drained();
}

void BulkBytesDoNotExpandRequestReplenishment() {
    // Without a reported device limit, retain logical-request accounting;
    // never substitute an assumed 4 KiB command size. The caller already
    // present at the boundary retains its allowance.
    for (const size_t bulk_bytes : {kUnit, 16 * kUnit, 256 * kUnit}) {
        Fixture f;
        auto& s = f.scheduler;
        f.tier.store(200);
        s.SetCallersInside(4);
        const auto caller = s.Acquire(IoAccount::kGetRead, kUnit);
        const auto background = s.Acquire(IoAccount::kCompactWrite, bulk_bytes);
        size_t replacements = 0;
        while (replacements < 32 && s.PressureFits(IoAccount::kGetRead, 1)) {
            const auto next = s.Acquire(IoAccount::kGetRead, kUnit);
            s.Complete(next, 1000, kUnit);
            ++replacements;
        }
        // One caller present at the boundary + the fractional caller share
        // of one higher-pressure request. The crossing completion finishes.
        Check(replacements == 2,
              "bulk bytes enlarged the unfinished cohort's request allowance");
        s.Complete(background, 1000, bulk_bytes);
        Check(s.PressureFits(IoAccount::kGetRead, 1),
              "completed bulk request retained a replenishment restriction");
        s.Complete(caller, 1000, kUnit);
        f.Drained();
    }
}

void ScanWaveReturnsEveryRequest() {
    Fixture f;
    auto& s = f.scheduler;
    f.tier.store(200);
    s.SetCallersInside(4);
    const auto caller = s.Acquire(IoAccount::kGetRead, kUnit);
    const auto background = s.Acquire(IoAccount::kCompactWrite, 256 * kUnit);
    const auto wave = s.Acquire(IoAccount::kScanRead, 3 * kUnit, 3);
    s.Complete(wave, 1000, kUnit); // One short wave still retires three requests.
    Check(!s.PressureFits(IoAccount::kGetRead, 1),
          "scan wave replenished as one request or only its returned bytes");
    s.Complete(background, 1000, 256 * kUnit);
    s.Complete(caller, 1000, kUnit);
    f.Drained();
}

void LaterCompletionCannotRetireOlderWork() {
    PressureIoGate gate;
    PressureIoGate::Weights pressure{{0.5, 1, 1, 1}};
    const auto victim = PressureIoGate::kMergeRead;
    const auto caller = PressureIoGate::kCaller;
    gate.Announce(victim, 256);
    const unsigned old = gate.Admit(victim, 256);
    gate.Announce(victim, 1);
    const unsigned later = gate.Admit(victim, 1);
    Check(old != later, "new arrival joined the closed cohort");
    gate.Complete(victim, later, 1, 1);
    size_t completed = 0;
    for (; completed < 10000 && gate.Fits(caller, pressure); ++completed) {
        gate.Announce(caller, 1);
        const auto token = gate.Admit(caller, 1);
        gate.Complete(caller, token, 1, 1);
    }
    Check(completed > 0 && completed < 10000,
          "later completion erased protection for unfinished older work");
    pressure[victim] = 0;
    Check(gate.Fits(caller, pressure), "zero-pressure pipeline reserved service");
    pressure[victim] = 1;
    Check(!gate.Fits(caller, pressure), "pressure update lost unfinished work");
    gate.Complete(victim, old, 256, 256);
    Check(gate.Fits(caller, pressure), "retired cohort retained its restriction");
    Check(gate.Outstanding(victim) == 0 && gate.Admitted(victim) == 0,
          "out-of-order completion leaked units");
    // No historical penalty carries into the next active interval.
    gate.Announce(victim, 1);
    const auto fresh = gate.Admit(victim, 1);
    Check(gate.Fits(caller, pressure), "idle pipeline retained historical debt");
    gate.Complete(victim, fresh, 1, 1);
}

void ForegroundAlsoGetsProtection() {
    PressureIoGate gate;
    const PressureIoGate::Weights pressure{{1, 0.5, 0.5, 0.5}};
    gate.Announce(PressureIoGate::kCaller, 1);
    const auto held = gate.Admit(PressureIoGate::kCaller, 1);
    size_t completed = 0;
    for (; completed < 10000 && gate.Fits(PressureIoGate::kMergeWrite, pressure); ++completed) {
        gate.Announce(PressureIoGate::kMergeWrite, 16);
        const auto token = gate.Admit(PressureIoGate::kMergeWrite, 16);
        gate.Complete(PressureIoGate::kMergeWrite, token, 16, 16);
    }
    Check(completed > 0 && completed < 10000, "background replenishment starved callers");
    gate.Complete(PressureIoGate::kCaller, held, 1, 1);
    Check(gate.Fits(PressureIoGate::kMergeWrite, pressure), "caller completion left background blocked");
}

void WalAndFailedOperationsDrain() {
    Fixture f;
    auto& s = f.scheduler;
    f.sets.store(4);
    f.tier.store(200);
    const auto read = s.Acquire(IoAccount::kScanRead, 5 * kUnit, 5);
    const auto write = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit);
    const auto flush = s.Acquire(IoAccount::kFlushWrite, 16 * kUnit);
    for (size_t i = 0; i < 1000; ++i) {
        const auto wal = s.Acquire(IoAccount::kWalWrite, kUnit);
        s.Complete(wal, 1000, kUnit);
    }
    const auto sync = s.Acquire(IoAccount::kWalFsync, 0);
    s.Complete(sync, 1000, 0);
    s.Complete(read, 1000, kUnit);  // short
    s.Complete(write, 1000, 0);     // failed
    s.Complete(flush, 1000, 16 * kUnit);
    Check(s.GetStats().classes[IoAccount::kWalWrite].queue_ns == 0, "WAL waited for admission");
    f.Drained();
}

void ConcurrentGenerationsDrain() {
    Fixture f;
    f.sets.store(2);
    f.tier.store(100);
    std::vector<std::thread> workers;
    const IoAccount::Class classes[] = {IoAccount::kGetRead, IoAccount::kScanRead,
        IoAccount::kCompactRead, IoAccount::kCompactWrite, IoAccount::kFlushWrite};
    for (size_t i = 0; i < 10; ++i) {
        workers.emplace_back([&, i] {
            for (size_t j = 0; j < 2000; ++j) {
                const size_t units = 1 + (j % 17);
                const auto ticket = f.scheduler.Acquire(classes[i % 5], units * kUnit);
                if (j % 7 == 0) std::this_thread::yield();
                f.scheduler.Complete(ticket, 1000, units * kUnit);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    f.Drained();
}

void EveryPositivePressurePipelineIsProtected() {
    for (size_t p = 0; p < PressureIoGate::kPipes; ++p) {
        for (size_t v = 0; v < PressureIoGate::kPipes; ++v) {
            if (p == v) continue;
            for (const long double peer_pressure : {0.25L, 0.5L, 1.0L}) {
                PressureIoGate gate;
                PressureIoGate::Weights pressure{};
                pressure[p] = 1;
                pressure[v] = peer_pressure;
                const auto active = static_cast<PressureIoGate::Pipe>(p);
                const auto peer = static_cast<PressureIoGate::Pipe>(v);
                gate.Announce(peer, 1);
                const auto held = gate.Admit(peer, 1);
                size_t completed = 0;
                while (completed < 96 * 32 && gate.Fits(active, pressure)) {
                    gate.Announce(active, 1);
                    const auto token = gate.Admit(active, 1);
                    gate.Complete(active, token, 1, 1);
                    ++completed;
                }
                Check(completed == static_cast<size_t>(1 / peer_pressure) + 1,
                      "higher/equal pressure bypassed held work without a bound");
                pressure[v] = 0;
                Check(gate.Fits(active, pressure), "zero pressure reserved service");
                pressure[v] = peer_pressure;
                Check(!gate.Fits(active, pressure), "pressure update forgot held work");
                gate.Complete(peer, held, 1, 1);
                Check(gate.Fits(active, pressure), "completed cohort kept its restriction");
            }
        }
    }
}

void DeviceTransferAccounting() {
    Fixture f;
    auto& s = f.scheduler;
    constexpr size_t limit = 128u << 10; // Injected fixture capability, not production policy.
    s.SetTransferLimit(limit);
    Check(s.TransferUnits(0) == 1 && s.TransferUnits(4096) == 1 &&
          s.TransferUnits(limit) == 1 && s.TransferUnits(limit + 1) == 2 &&
          s.TransferUnits(8 * limit) == 8, "device request splits were miscounted");
    const auto small = s.Acquire(IoAccount::kCompactWrite, 4096);
    const auto bulk = s.Acquire(IoAccount::kCompactRead, 8 * limit);
    Check(small.pressure_units == 1 && bulk.pressure_units == 8,
          "logical bulk syscall was charged as one device transfer");
    const auto wave = s.Acquire(IoAccount::kScanRead, 8 * limit + 4096, 9);
    Check(wave.pressure_units == 9, "wave rounding combined separate requests");
    // A completion uses its original charge, even if a future mount changes
    // the reported limit. Error and short completions return every credit.
    s.SetTransferLimit(limit * 2);
    s.Complete(bulk, 1000, 0);
    s.Complete(small, 1000, 4096);
    s.Complete(wave, 1000, 4096);
    f.Drained();
}

void BulkTransferAllowance() {
    for (size_t bytes : {size_t{4096}, size_t{1u << 20}}) {
        Fixture f;
        auto& s = f.scheduler;
        s.SetTransferLimit(128u << 10);
        s.SetCallersInside(1);
        f.tier.store(200);
        const auto caller = s.Acquire(IoAccount::kGetRead, 4096);
        const auto bulk = s.Acquire(IoAccount::kCompactRead, bytes);
        size_t replacements = 0;
        while (replacements < 32 && s.PressureFits(IoAccount::kGetRead, 1)) {
            const auto next = s.Acquire(IoAccount::kGetRead, 4096);
            s.Complete(next, 1000, 4096);
            ++replacements;
        }
        Check(replacements == (bytes == 4096 ? 3u : 10u),
              "bulk transfer received small-request or page-byte entitlement");
        s.Complete(bulk, 1000, bytes);
        s.Complete(caller, 1000, 4096);
        f.Drained();
    }
}

void PressureChangeReleasesWaiter() {
    Fixture f;
    auto& s = f.scheduler;
    f.tier.store(100);
    s.SetCallersInside(8);
    const auto held = s.Acquire(IoAccount::kCompactWrite, kUnit);
    std::atomic<bool> done{false};
    std::thread caller([&] {
        for (size_t i = 0; i < 2; ++i) {
            const auto ticket = s.Acquire(IoAccount::kScanRead, kUnit);
            s.Complete(ticket, 1000, kUnit);
        }
        done.store(true);
    });
    Check(Until([&] {
        return done.load() || s.GetStats().classes[IoAccount::kScanRead].queued != 0;
    }), "lower-pressure caller never reached its replenishment boundary");
    Check(!done.load(), "higher-pressure held work received no protection");
    s.SetCallersInside(1);
    const bool released = Until([&] { return done.load(); });
    // Release and join even on failure; the assertion must not rely on the
    // held operation finishing: increased pressure buys a larger finite allowance.
    s.Complete(held, 1000, kUnit);
    caller.join();
    Check(released, "pressure change did not wake the caller with newly available allowance");
    f.Drained();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--pressure-order-only") {
        EveryPositivePressurePipelineIsProtected();
        PressureChangeReleasesWaiter();
        std::cout << "PASS pressure ordering and waiter release\n";
        return 0;
    }
    Check(argc == 1, "unknown test argument");
    ThinMaintenanceDoesNotCapCallers();
    CallerKindsDoNotCompete();
    HeldWorkBoundsReplenishment();
    BulkBytesDoNotExpandRequestReplenishment();
    ScanWaveReturnsEveryRequest();
    DeviceTransferAccounting();
    BulkTransferAllowance();
    LaterCompletionCannotRetireOlderWork();
    ForegroundAlsoGetsProtection();
    WalAndFailedOperationsDrain();
    ConcurrentGenerationsDrain();
    EveryPositivePressurePipelineIsProtected();
    PressureChangeReleasesWaiter();
    std::cout << "PASS pressure admission and completion invariants\n";
}
