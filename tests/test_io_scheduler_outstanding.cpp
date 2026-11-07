// Ready-request selection: no completion prerequisite, pressure/cost ordering,
// finite-arrival progress, exact accounting, and concurrent node lifetime.
#include "io_account.h"
#include "scan_compaction_pressure.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace axiom {
struct PressureIoGateTestPeer {
    static bool Hold(PressureIoGate& gate) { return gate.TryOwn(); }
    static bool HoldSinglePipeline(PressureIoGate& gate, PressureIoGate::Pipe pipe) {
        return gate.TryOwn(pipe);
    }
    static bool IdleSharing(const PressureIoGate& gate, PressureIoGate::Pipe pipe) {
        return gate.selecting_.load() == PressureIoGate::kIdle && gate.CanShare(pipe);
    }
    static void Release(PressureIoGate& gate) { gate.PassSelection(); }
};
}  // namespace axiom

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
    IoScheduler::PressurePipeline pipeline;
    Fixture() {
        scheduler.RegisterPressurePipeline(pipeline, &sets, 4, &tier);
        pipeline.SetCallersInside(96);
    }
    ~Fixture() { scheduler.UnregisterPressurePipeline(pipeline); }
    void Drained() {
        const auto stats = scheduler.GetStats();
        for (size_t i = 0; i < IoAccount::kNumClasses; ++i) {
            Check(stats.pr_outstanding[i] == 0, "outstanding requests leaked");
            Check(stats.pr_inflight[i] == 0, "admitted requests leaked");
            Check(stats.classes[i].queued == 0, "sleeping producer leaked");
        }
    }
};

void ThinMaintenanceDoesNotCapCallers() {
    Fixture f;
    auto& s = f.scheduler;
    f.pipeline.SetFoldRelief(0.375);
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
    f.pipeline.SetFoldRelief(0.5);  // Fold planning alone is not admitted device work.
    std::vector<Ticket> held;
    for (size_t i = 0; i < 96; ++i)
        held.push_back(s.Acquire(i % 2 ? IoAccount::kGetRead : IoAccount::kScanRead,
                                 kUnit));
    for (const auto& ticket : held) s.Complete(ticket, 1000, kUnit);
    f.Drained();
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


void ConcurrentRequestsDrain() {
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


void DeviceTransferAccounting() {
    Fixture f;
    auto& s = f.scheduler;
    constexpr size_t limit = 128u << 10; // Injected fixture capability, not production policy.
    Check(s.TransferUnits(0, limit) == 1 && s.TransferUnits(4096, limit) == 1 &&
          s.TransferUnits(limit, limit) == 1 && s.TransferUnits(limit + 1, limit) == 2 &&
          s.TransferUnits(8 * limit, limit) == 8 && s.TransferUnits(8 * limit, 0) == 1,
          "device request splits were miscounted");
    const auto small = s.Acquire(IoAccount::kCompactWrite, 4096, 1, limit);
    const auto bulk = s.Acquire(IoAccount::kCompactRead, 8 * limit, 1, limit);
    Check(small.pressure_units == 1 && bulk.pressure_units == 8,
          "logical bulk syscall was charged as one device transfer");
    const auto wave = s.Acquire(IoAccount::kScanRead, 8 * limit + 4096, 9, limit);
    Check(wave.pressure_units == 9, "wave rounding combined separate requests");
    // Interleaving another device cannot replace an earlier owner's capability
    // at admission or completion. Failed/short completions return exact charges.
    const auto other = s.Acquire(IoAccount::kCompactRead, 8 * limit, 1, 2 * limit);
    const auto again = s.Acquire(IoAccount::kCompactRead, 8 * limit, 1, limit);
    Check(other.pressure_units == 4 && again.pressure_units == 8 &&
          s.GetStats().pr_inflight[IoAccount::kCompactRead] == 20,
          "another owner's transfer capability changed live or later requests");
    s.Complete(other, 1000, 0);
    Check(s.GetStats().pr_inflight[IoAccount::kCompactRead] == 16,
          "completion returned another owner's charge");
    s.Complete(again, 1000, 4096);
    s.Complete(bulk, 1000, 0);
    s.Complete(small, 1000, 4096);
    s.Complete(wave, 1000, 4096);
    f.Drained();
}


void HeldIoDoesNotStopIndependentWork() {
    const IoAccount::Class classes[] = {IoAccount::kGetRead, IoAccount::kCompactRead,
        IoAccount::kCompactWrite, IoAccount::kFlushWrite};
    for (const auto older_class : classes) {
        for (const auto ready_class : classes) {
            if (older_class == ready_class) continue;
            Fixture f;
            f.tier.store(200);
            f.sets.store(4);
            f.pipeline.SetCallersInside(1);
            const auto held = f.scheduler.Acquire(older_class, kUnit);
            std::atomic<bool> done{false};
            std::thread producer([&] {
                for (size_t i = 0; i < 512; ++i) {
                    const auto next = f.scheduler.Acquire(ready_class, kUnit);
                    f.scheduler.Complete(next, 1000, kUnit);
                }
                done.store(true);
            });
            const bool independent = Until([&] { return done.load(); });
            f.scheduler.Complete(held, 1000, kUnit);
            producer.join();
            Check(independent, "ready work depended on an older I/O completing");
            f.Drained();
        }
    }
}

struct ReadySpec {
    PressureIoGate::Pipe pipe;
    uint64_t units;
};

std::vector<PressureIoGate::Result> SelectTogether(
    const std::vector<ReadySpec>& specs, const PressureIoGate::Weights& weights) {
    PressureIoGate gate;
    Check(axiom::PressureIoGateTestPeer::Hold(gate), "fixture could not hold selection");
    std::atomic<size_t> waiting{0};
    std::vector<PressureIoGate::Result> results(specs.size());
    std::vector<std::thread> producers;
    // Deliberately publish each request, in order, before allowing selection.
    // This controls READY work, never device completion or wall-clock delays.
    for (size_t i = 0; i < specs.size(); ++i) {
        producers.emplace_back([&, i] {
            results[i] = gate.Acquire(specs[i].pipe, specs[i].units,
                [&] { return weights; }, [&](bool value) {
                    if (value) waiting.fetch_add(1);
                    else waiting.fetch_sub(1);
                });
        });
        Check(Until([&] { return waiting.load() == i + 1; }), "request did not publish");
    }
    axiom::PressureIoGateTestPeer::Release(gate);
    for (auto& producer : producers) producer.join();
    Check(waiting.load() == 0, "selection left a sleeping producer");
    for (const auto& result : results) Check(result.contended, "request bypassed ready selection");
    return results;
}

void PressureAndTransferCostChooseReadyWork() {
    using G = PressureIoGate;
    const auto result = SelectTogether(
        {{G::kCaller, 1}, {G::kCaller, 1}, {G::kCaller, 1}, {G::kCaller, 1},
         {G::kMergeRead, 1}, {G::kMergeWrite, 8}, {G::kFlush, 1}},
        {{1, 0.5L, 1, 0}});
    Check(result[0].order == 1 && result[1].order == 2 && result[4].order == 3 &&
          result[2].order == 4 && result[3].order == 5 && result[5].order == 6 &&
          result[6].order == 7, "pressure/cost ordering or best-effort progress failed");
    for (const auto& r : result) Check(r.competing_pipes, "mixed ready queues were not counted");

    const auto higher_write = SelectTogether({{G::kCaller, 1}, {G::kMergeWrite, 1}},
                                             {{0.25L, 0, 1, 0}});
    Check(higher_write[1].order < higher_write[0].order,
          "higher write pressure did not change admission order");
    const auto higher_read = SelectTogether({{G::kCaller, 1}, {G::kMergeWrite, 1}},
                                            {{1, 0, 0.25L, 0}});
    Check(higher_read[0].order < higher_read[1].order,
          "higher caller pressure did not change admission order");
    const auto wider_read = SelectTogether({{G::kCaller, 8}, {G::kMergeWrite, 1}},
                                           {{1, 0, 1, 0}});
    Check(wider_read[1].order < wider_read[0].order,
          "large request was treated as one device transfer");
}

void ReadyFifoAndZeroPressureProgress() {
    using G = PressureIoGate;
    const auto fifo = SelectTogether({{G::kCaller, 8}, {G::kCaller, 1}, {G::kMergeRead, 1}},
                                     {{1, 1, 0, 0}});
    Check(fifo[2].order == 1 && fifo[0].order == 2 && fifo[1].order == 3,
          "small newer request passed its pipeline's older ready request");
    const auto zero = SelectTogether({{G::kCaller, 1}, {G::kMergeRead, 8},
                                     {G::kMergeWrite, 1}, {G::kFlush, 1}}, {{0, 0, 0, 0}});
    std::array<bool, 4> seen{};
    for (const auto& r : zero) {
        Check(r.order >= 1 && r.order <= 4 && !seen[r.order - 1],
              "zero-pressure ready work was lost or selected twice");
        seen[r.order - 1] = true;
    }
}

void SamePipelineAdmissionDoesNotSerialize() {
    using G = PressureIoGate;
    G gate;
    Check(axiom::PressureIoGateTestPeer::HoldSinglePipeline(gate, G::kCaller),
          "fixture could not hold single-pipeline admission");
    std::atomic<size_t> reached{0}, sleeping{0};
    const auto weights = [] { return G::Weights{{0.25L, 0, 1, 0}}; };
    auto wait_count = [&](bool value) {
        if (value) sleeping.fetch_add(1);
        else sleeping.fetch_sub(1);
    };
    // Hold the selection owner, not device I/O. Every independent caller
    // must still pass when there is no queued priority decision to make.
    std::vector<std::thread> callers;
    for (size_t i = 0; i < 8; ++i) {
        callers.emplace_back([&] {
            for (size_t j = 0; j < 512; ++j) {
                const auto result = gate.Acquire(G::kCaller, 1, weights, wait_count);
                Check(!result.contended && result.order == 0,
                      "same-pipeline admission acquired a serial order");
                reached.fetch_add(1);
            }
        });
    }
    const bool concurrent = Until([&] { return reached.load() == 8 * 512; });
    if (!concurrent) axiom::PressureIoGateTestPeer::Release(gate);
    for (auto& caller : callers) caller.join();
    Check(concurrent, "same-pipeline callers depended on the admission owner");

    // Once a different pipeline publishes work, later callers must join the
    // pressure decision instead of bypassing that ready request.
    G::Result write, read;
    std::thread writer([&] { write = gate.Acquire(G::kMergeWrite, 1, weights, wait_count); });
    Check(Until([&] { return sleeping.load() == 1; }), "writer did not publish");
    std::thread reader([&] { read = gate.Acquire(G::kCaller, 1, weights, wait_count); });
    Check(Until([&] { return sleeping.load() == 2; }),
          "caller bypassed a different pipeline's queued work");
    axiom::PressureIoGateTestPeer::Release(gate);
    writer.join();
    reader.join();
    Check(write.order == 1 && read.order == 2 && write.competing_pipes &&
          read.competing_pipes && sleeping.load() == 0,
          "shared admission lost pressure order or a wakeup");
    Check(axiom::PressureIoGateTestPeer::IdleSharing(gate, G::kCaller),
          "drained mixed selection lost idle same-pipeline sharing");
}

void IdleSamePipelineAdmissionDoesNotCreateAQueue() {
    using G = PressureIoGate;
    G gate;
    std::atomic<size_t> pressure_reads{0}, waits{0}, reached{0};
    const auto weights = [&] {
        pressure_reads.fetch_add(1);
        return G::Weights{{1, 1, 1, 1}};
    };
    const auto waiting = [&](bool value) {
        if (value) waits.fetch_add(1);
    };
    gate.Acquire(G::kCaller, 1, weights, waiting);
    // No selection owner is held. The idle state itself must admit this
    // pipeline without competing for ownership and creating a new queue.
    Check(axiom::PressureIoGateTestPeer::IdleSharing(gate, G::kCaller),
          "idle same-pipeline admission still needs exclusive ownership");
    std::atomic<bool> start{false};
    std::vector<std::thread> callers;
    for (size_t i = 0; i < 8; ++i) {
        callers.emplace_back([&] {
            while (!start.load()) std::this_thread::yield();
            for (size_t j = 0; j < 512; ++j) {
                const auto result = gate.Acquire(G::kCaller, 1, weights, waiting);
                Check(!result.contended && result.order == 0,
                      "idle same-pipeline callers created selection work");
                reached.fetch_add(1);
            }
        });
    }
    start.store(true);
    for (auto& caller : callers) caller.join();
    Check(reached.load() == 8 * 512 && pressure_reads.load() == 0 && waits.load() == 0,
          "same-pipeline admission introduced a selection dependency");
    // The hint follows actual admission; it is not a permanently favored pipe.
    gate.Acquire(G::kMergeWrite, 1, weights, waiting);
    Check(axiom::PressureIoGateTestPeer::IdleSharing(gate, G::kMergeWrite) &&
          !axiom::PressureIoGateTestPeer::IdleSharing(gate, G::kCaller),
          "idle sharing did not follow the newly admitted pipeline");
}

void NewArrivalsCannotExcludeEarlierReadyWork() {
    using G = PressureIoGate;
    G gate;
    Check(axiom::PressureIoGateTestPeer::Hold(gate), "fixture could not hold selection");
    std::atomic<size_t> sleeping{0};
    std::atomic<bool> captured{false}, release{false};
    G::Result first, second;
    auto wait_count = [&](bool value) {
        if (value) sleeping.fetch_add(1);
        else sleeping.fetch_sub(1);
    };
    auto pressure = [&] {
        if (!captured.exchange(true)) {
            while (!release.load()) std::this_thread::yield();
        }
        return G::Weights{{1, 0, 0, 0}};
    };
    std::thread best_effort([&] {
        first = gate.Acquire(G::kFlush, 8, pressure, wait_count);
    });
    Check(Until([&] { return sleeping.load() == 1; }), "first request did not publish");
    axiom::PressureIoGateTestPeer::Release(gate);
    Check(Until([&] { return captured.load(); }), "ready set was not captured");
    std::thread newer([&] {
        second = gate.Acquire(G::kCaller, 1, pressure, wait_count);
    });
    Check(Until([&] { return sleeping.load() == 1; }), "new arrival did not publish");
    release.store(true);
    best_effort.join();
    newer.join();
    Check(first.order < second.order,
          "new positive-pressure arrival excluded an older best-effort request");
    Check(sleeping.load() == 0, "handoff stranded a ready request");
}

void ScanWaveAndOutOfOrderCompletionDrain() {
    Fixture f;
    auto& s = f.scheduler;
    constexpr size_t limit = 128u << 10;
    const auto old = s.Acquire(IoAccount::kCompactRead, 1u << 20, 1, limit);
    const auto later = s.Acquire(IoAccount::kCompactRead, kUnit, 1, limit);
    const auto wave = s.Acquire(IoAccount::kScanRead, 5 * kUnit, 5, limit);
    Check(old.pressure_units == 8 && wave.pressure_units == 5,
          "large I/O or separate scan requests were undercharged");
    s.Complete(later, 1000, 0);
    Check(s.GetStats().pr_inflight[IoAccount::kCompactRead] == 8,
          "later completion returned the older I/O's charge");
    s.Complete(wave, 1000, kUnit);
    Check(s.GetStats().pr_inflight[IoAccount::kScanRead] == 0,
          "short scan wave leaked original request charges");
    s.Complete(old, 1000, 0);
    f.Drained();
}

void ScanInitialConcurrencyAndLaterProgress() {
    using P = axiom::ScanCompactionPressure;
    P pressure;
    pressure.SetPressure(0.5);
    pressure.Begin(P::kWrite, 4); // Deliberately remains unfinished.
    pressure.Begin(P::kWrite, 4); // A later request may complete first.
    std::vector<P::Scan> scans;
    for (size_t i = 0; i < 96; ++i) scans.push_back(pressure.AcquireScan(1));
    Check(pressure.GetStats().scans_outstanding == 96 && pressure.GetStats().waits == 0,
          "thin compaction limited initial scan concurrency");
    // Settle 20 transfers; keep the rest in flight. The next replenishment
    // exceeds the pressure-weighted allowance, regardless of remaining depth.
    for (size_t i = 0; i < 20; ++i) scans[i].Reset();
    std::atomic<bool> admitted{false};
    std::thread next([&] {
        auto scan = pressure.AcquireScan(1);
        admitted.store(true);
    });
    const bool waiting = Until([&] { return pressure.GetStats().waiters == 1; });
    pressure.Begin(P::kRead, 64);
    pressure.Complete(P::kRead, 64);
    const bool separate = !admitted.load();
    pressure.Complete(P::kWrite, 4); // Later completion, not the held request.
    const bool later_progress = Until([&] { return admitted.load(); });
    const bool retained = pressure.GetStats().compaction_outstanding[P::kWrite] == 4;
    pressure.Complete(P::kWrite, 4);
    next.join();
    scans.clear();
    Check(waiting && separate && later_progress && retained,
          "scan feedback lost independent write progress or released an older charge");
    Check(pressure.GetStats().scans_outstanding == 0, "scan work did not drain");
}

void ScanReplenishmentIsBoundedAndPressureCanFall() {
    using P = axiom::ScanCompactionPressure;
    for (const bool lower_pressure : {false, true}) {
        P pressure, other_database;
        pressure.SetPressure(0.5);
        // No historical credit from completed compaction during scan idleness.
        pressure.Begin(P::kWrite, 1000000);
        pressure.Complete(P::kWrite, 1000000);
        pressure.Begin(P::kWrite, 2);
        std::atomic<unsigned> completed{0};
        std::thread scans([&] {
            for (unsigned i = 0; i < 1000; ++i) {
                auto scan = pressure.AcquireScan(1);
                scan.Reset();
                completed.fetch_add(1);
            }
        });
        const bool waited = Until([&] { return pressure.GetStats().waiters == 1; });
        const auto before = completed.load();
        for (size_t i = 0; i < 1000; ++i) {
            auto scan = other_database.AcquireScan(1);
        }
        const bool isolated = completed.load() == before;
        if (lower_pressure) pressure.SetPressure(0); // Scan/Get demand changed.
        else pressure.Complete(P::kWrite, 2);
        const bool resumed = Until([&] { return completed.load() == 1000; });
        if (lower_pressure) pressure.Complete(P::kWrite, 2);
        scans.join();
        Check(waited && before == 5 && isolated && resumed,
              "unbounded scan bypass, historical credit, cross-database feedback, or lost wake");
    }
}

void WaitingScanReobservesDemand() {
    using P = axiom::ScanCompactionPressure;
    P pressure;
    pressure.SetPressure(1);
    pressure.Begin(P::kWrite, 1);
    { auto scan = pressure.AcquireScan(2); }
    bool observed = false;
    auto scan = pressure.AcquireScan(1, [&] {
        observed = true;
        pressure.SetPressure(0);
    });
    Check(observed, "stalled compaction prevented demand from being reobserved");
    pressure.Complete(P::kWrite, 1);
}

void ConcurrentScanFeedbackDrains() {
    using P = axiom::ScanCompactionPressure;
    P pressure;
    pressure.SetPressure(0.75);
    pressure.Begin(P::kWrite, 1);
    std::vector<std::thread> scans, compaction;
    for (size_t i = 0; i < 4; ++i)
        scans.emplace_back([&] {
            for (size_t j = 0; j < 2000; ++j) {
                auto scan = pressure.AcquireScan(1 + j % 7);
                if (j % 11 == 0) std::this_thread::yield();
            }
        });
    for (const auto kind : {P::kRead, P::kWrite})
        compaction.emplace_back([&, kind] {
            for (size_t j = 0; j < 3000; ++j) {
                const uint64_t units = 1 + j % 13;
                pressure.Begin(kind, units);
                if (j % 7 == 0) std::this_thread::yield();
                pressure.Complete(kind, units);
            }
        });
    for (auto& thread : compaction) thread.join();
    pressure.Complete(P::kWrite, 1);
    for (auto& thread : scans) thread.join();
    const auto stats = pressure.GetStats();
    Check(stats.scans_outstanding == 0 && stats.waiters == 0 &&
          stats.compaction_outstanding[0] == 0 && stats.compaction_outstanding[1] == 0,
          "concurrent scan feedback did not drain");
}

void PipelineReliefHasAnOwner() {
    Fixture f;
    f.tier.store(0);
    std::atomic<size_t> other_sets{0};
    IoScheduler::PressurePipeline other;
    f.pipeline.SetFoldRelief(0.8);
    Check(f.scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.8,
          "registered pipeline could not publish relief");
    f.scheduler.RegisterPressurePipeline(other, &other_sets, 4, &f.tier);
    other.SetFoldRelief(0.25);
    Check(f.scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.8,
          "new owner erased an existing pipeline's relief");
    f.pipeline.SetFoldRelief(0.9);
    Check(f.scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.9,
          "live owner lost its pressure update after another database opened");
    f.scheduler.UnregisterPressurePipeline(f.pipeline);
    Check(f.scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.25,
          "another database changed the current pipeline's relief");
    f.scheduler.UnregisterPressurePipeline(other);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--pressure-order-only") {
        PressureAndTransferCostChooseReadyWork();
        ReadyFifoAndZeroPressureProgress();
        SamePipelineAdmissionDoesNotSerialize();
        IdleSamePipelineAdmissionDoesNotCreateAQueue();
        NewArrivalsCannotExcludeEarlierReadyWork();
        std::cout << "PASS pressure ordering and ready-request progress\n";
        return 0;
    }
    Check(argc == 1, "unknown test argument");
    ThinMaintenanceDoesNotCapCallers();
    CallerKindsDoNotCompete();
    HeldIoDoesNotStopIndependentWork();
    PressureAndTransferCostChooseReadyWork();
    ReadyFifoAndZeroPressureProgress();
    SamePipelineAdmissionDoesNotSerialize();
    IdleSamePipelineAdmissionDoesNotCreateAQueue();
    NewArrivalsCannotExcludeEarlierReadyWork();
    ScanWaveAndOutOfOrderCompletionDrain();
    DeviceTransferAccounting();
    WalAndFailedOperationsDrain();
    ConcurrentRequestsDrain();
    ScanInitialConcurrencyAndLaterProgress();
    ScanReplenishmentIsBoundedAndPressureCanFall();
    WaitingScanReobservesDemand();
    ConcurrentScanFeedbackDrains();
    PipelineReliefHasAnOwner();
    std::cout << "PASS ready selection, independence and completion accounting\n";
}
