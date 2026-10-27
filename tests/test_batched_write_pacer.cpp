#define AXIOM_TEST_PACER_HOOKS 1
#include "batched_write_pacer.h"
#include "write_pace_sleep.h"

#include <chrono>
#include <future>
#include <iostream>
#include <queue>
#include <stdexcept>
#include <thread>

namespace axiom {
struct BatchedWritePacerTestPeer {
    struct View { uint64_t clock, unused, held; size_t writers, slots; };
    static View Read(const BatchedWritePacer& pacer) {
        std::lock_guard<std::mutex> lock(pacer.state_->mutex);
        std::vector<std::unique_lock<std::mutex>> owned;
        for (const auto& s : pacer.state_->slots) owned.emplace_back(s->refill_mutex);
        const bool batched = pacer.state_->native && pacer.state_->granularity != 0;
        const auto pair = batched ? pacer.state_->clock.Read()
            : detail::NativePaceClock::Value{pacer.state_->exact_clock.load(), 0};
        View v{pair.clock, 0, 0, pacer.state_->writers.load(), pacer.state_->slots.size()};
        for (const auto& s : pacer.state_->slots) if (s->epoch == pair.epoch) {
            v.unused += s->remaining.load();
            v.held += s->held;
        }
        return v;
    }
    static auto HoldRefill(BatchedWritePacer& pacer) {
        return std::unique_lock<std::mutex>(pacer.state_->mutex);
    }
    static void* SlotIdentity(BatchedWritePacer& pacer, size_t index) {
        return pacer.state_->slots.at(index).get();
    }
    static void Hook(BatchedWritePacer& pacer, void (*hook)(void*, void*), void* context) {
        pacer.state_->after_charge = hook;
        pacer.state_->hook_context = context;
    }
    static auto Clock(BatchedWritePacer& pacer) { return pacer.state_->clock.Read(); }
    static uint64_t PublishedEpoch(BatchedWritePacer& pacer) {
        return pacer.state_->clock.ReadEpoch();
    }
};
}
namespace {
using Pacer = axiom::BatchedWritePacer;
using Peer = axiom::BatchedWritePacerTestPeer;
using namespace std::chrono_literals;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void Accounting() {
    Pacer pacer;
    constexpr uint64_t now = 100000, granularity = 55105;
    uint64_t charged = 0;
    {
        Pacer::LocalState writers[16];
        // Registration changes the share without changing the aggregate bound.
        for (size_t n = 0; n < 16; ++n) {
            pacer.Acquire(writers[n]);
            for (size_t i = 0; i < 1000; ++i) {
                // Changing the price also covers variable-sized writes.
                const uint64_t cost = i % 19 == 0 ? 100000 : (i % 17 + 1) * 31;
                const auto deadline = pacer.Reserve(writers[i % (n + 1)], now, cost, granularity);
                charged += cost;
                const auto view = Peer::Read(pacer);
                Require(view.clock == now + charged + view.unused, "lost or double-charged service");
                Require(view.unused <= view.held && view.held <= granularity,
                        "unused service exceeded global bound");
                const uint64_t exact = now + charged - cost;
                Require(deadline <= exact && deadline + granularity >= exact,
                        "admission time exceeded the prepaid-service error bound");
            }
        }
    }
    auto view = Peer::Read(pacer);
    Require(view.writers == 0 && view.unused == 0 && view.held == 0 &&
            view.clock == now + charged, "thread exit lost consumed service or retained unused credit");
    Pacer::LocalState next;
    pacer.Acquire(next);
    Require(Peer::Read(pacer).slots == 16, "retired slots were not reused");
    const auto idle = view.clock + 1000000;
    pacer.Reserve(next, idle, 400, granularity);
    view = Peer::Read(pacer);
    Require(view.clock == idle + 400 + view.unused, "idle reset reused stale credit");
    pacer.Reserve(next, view.clock + 1000000, 100000, granularity);
    const auto after = Peer::Read(pacer);
    Require(after.unused == 0 && after.clock == view.clock + 1100000,
            "large write retained stale prepaid service");
}

void IndependentProgress() {
    Pacer pacer;
    Pacer::LocalState writer;
    pacer.Acquire(writer);
    pacer.Reserve(writer, 100000, 100, 10000);
    for (uint64_t cost : {uint64_t{100}, uint64_t{20000}}) {
        auto held = Peer::HoldRefill(pacer);
        auto operation = std::async(std::launch::async, [&] {
            return pacer.Reserve(writer, 100000, cost, 10000);
        });
        const bool ready = operation.wait_for(500ms) == std::future_status::ready;
        held.unlock();
        operation.get();
        Require(ready, "local debit or large exact charge waited for the refill mutex");
    }
}

// Credits may be exhausted or stale when another operation owns the shared
// administration lock. An already registered writer must still be able to
// account its write. Test both cases: the previous test covered only prepaid
// local debits and large direct charges, bypassing the failed refill path.
void ExhaustedAndIdleProgress() {
    for (bool idle : {false, true}) {
        Pacer pacer;
        Pacer::LocalState seed, empty;
        pacer.Acquire(seed);
        pacer.Acquire(empty);
        constexpr uint64_t granularity = 10000, initial = 100000;
        pacer.Reserve(seed, initial, 100, granularity);
        const auto before = Peer::Read(pacer);
        const uint64_t now = idle ? before.clock + 1000000 : initial;
        auto held = Peer::HoldRefill(pacer);
        auto operation = std::async(std::launch::async, [&] {
            return pacer.Reserve(empty, now, 100, granularity);
        });
        const bool ready = operation.wait_for(500ms) == std::future_status::ready;
        held.unlock();
        operation.get();
        Require(ready, idle
            ? "idle-clock admission waited for the shared administration lock"
            : "empty-credit admission waited for the shared administration lock");
        const auto after = Peer::Read(pacer);
        Require(after.unused <= after.held && after.held <= granularity,
                "independent refill exceeded the aggregate credit bound");
        if (!idle)
            Require(after.clock == initial + 200 + after.unused,
                    "independent refill lost or duplicated service");
    }
}

void PausedRefillAndIdleReset() {
    Pacer pacer;
    auto first = std::make_unique<Pacer::LocalState>();
    Pacer::LocalState other;
    pacer.Acquire(*first);
    pacer.Acquire(other);
    constexpr uint64_t now = 100000, granularity = 10000, idle = 2000000;
    pacer.Reserve(other, now, 100, granularity);
    struct Pause {
        void* target;
        std::promise<void> arrived;
        std::shared_future<void> release;
    };
    std::promise<void> release;
    Pause pause{Peer::SlotIdentity(pacer, 0), {}, release.get_future().share()};
    auto arrived = pause.arrived.get_future();
    Peer::Hook(pacer, [](void* context, void* slot) {
        auto& p = *static_cast<Pause*>(context);
        if (slot != p.target) return;
        p.arrived.set_value();
        p.release.wait();
    }, &pause);
    auto held = std::async(std::launch::async, [&] {
        return pacer.Reserve(*first, now, 100, granularity);
    });
    const bool entered = arrived.wait_for(500ms) == std::future_status::ready;
    if (!entered) {
        release.set_value(); held.get();
        throw std::runtime_error("refill did not reach the controlled pause");
    }
    // First exhaust this writer's credit while the other refill is paused;
    // then advance past all existing service and reset the idle generation.
    auto independent = std::async(std::launch::async, [&] {
        pacer.Reserve(other, now, 100000, granularity);
        return pacer.Reserve(other, idle, 100, granularity);
    });
    const bool ready = independent.wait_for(500ms) == std::future_status::ready;
    const auto after_other = Peer::Clock(pacer);
    release.set_value();
    held.get(); independent.get();
    Peer::Hook(pacer, nullptr, nullptr);
    Require(ready, "a paused refill blocked another writer's refill or idle reset");
    const auto after_first = Peer::Clock(pacer);
    Require(after_first.clock == after_other.clock && after_first.epoch == idle &&
            Peer::PublishedEpoch(pacer) == idle,
            "a paused refill overwrote the newer idle generation");
    auto view = Peer::Read(pacer);
    Require(view.clock == idle + 100 + view.unused && view.unused <= granularity,
            "expired refill credit was counted in the new generation");
    first.reset();
    Require(Peer::Clock(pacer).clock == after_first.clock,
            "retiring expired credit refunded another generation's service");
    first = std::make_unique<Pacer::LocalState>();
    pacer.Acquire(*first);
    pacer.Reserve(*first, idle, 100, granularity);
    view = Peer::Read(pacer);
    Require(view.clock == idle + 200 + view.unused && view.unused <= granularity,
            "a reused slot spent expired refill credit");
}

void ConcurrentAccounting() {
    Pacer pacer;
    constexpr size_t writers = 16, operations = 10000;
    std::atomic<size_t> registered{0};
    std::atomic<uint64_t> charged{0};
    std::atomic<bool> done{false};
    auto observer = std::async(std::launch::async, [&] {
        while (!done.load()) {
            pacer.Snapshot();
            std::this_thread::yield();
        }
    });
    std::vector<std::thread> threads;
    for (size_t t = 0; t < writers; ++t) threads.emplace_back([&, t] {
        auto& local = pacer.Local();
        registered.fetch_add(1);
        while (registered.load() != writers) std::this_thread::yield();
        uint64_t total = 0;
        for (size_t i = 0; i < operations; ++i) {
            const uint64_t cost = i % 23 == 0 ? 100000 : (i + t) % 1000 + 1;
            pacer.Reserve(local, 100000, cost, 55105);
            local.Source(t % 2 != 0);
            local.Record(cost);
            total += cost;
        }
        charged.fetch_add(total);
    });
    for (auto& thread : threads) thread.join();
    done.store(true); observer.get();
    const auto view = Peer::Read(pacer);
    const auto totals = pacer.Snapshot();
    Require(view.clock == 100000 + charged.load() && view.unused == 0 && view.writers == 0,
            "concurrent charges or refunds lost service");
    Require(totals.count == writers * operations && totals.total_ns == charged.load() &&
            totals.queue == writers / 2 * operations && totals.tier == totals.queue &&
            totals.max_ns == 100000, "live/retired diagnostics lost counts");
}

void ExactAndLifetime() {
    Pacer::LocalState local;
    {
        Pacer first;
        first.Acquire(local);
        Require(first.Reserve(local, 1000, 10, 0) == 1000 &&
                first.Reserve(local, 1000, 20, 0) == 1010 &&
                first.Reserve(local, 2000, 30, 0) == 2000,
                "disabled batching changed exact pacing");
        local.Record(17);
    }
    Pacer second;
    second.Acquire(local); // Releasing a lease after its Database is destroyed.
    Require(second.Snapshot().count == 0, "new engine inherited old diagnostics");
    second.Reserve(local, UINT64_MAX - 100, 40, 55105);
    auto view = Peer::Read(second);
    Require(view.clock == UINT64_MAX && view.unused == 60, "overflow granted unfunded credit");
    second.Reserve(local, UINT64_MAX - 100, UINT64_MAX, 55105);
    Require(Peer::Read(second).clock == UINT64_MAX, "clock wrapped on a large charge");
}

void RateAndIdleWriters(size_t writers) {
    Pacer pacer;
    std::vector<std::unique_ptr<Pacer::LocalState>> locals;
    using Ready = std::pair<uint64_t, size_t>;
    std::priority_queue<Ready, std::vector<Ready>, std::greater<Ready>> ready;
    for (size_t i = 0; i < writers; ++i) {
        locals.push_back(std::make_unique<Pacer::LocalState>());
        pacer.Acquire(*locals.back());
        ready.emplace(0, i);
    }
    constexpr uint64_t operations = 200000, overhead = 55105, cost = 700;
    uint64_t finished = 0;
    for (uint64_t i = 0; i < operations; ++i) {
        auto [now, writer] = ready.top(); ready.pop();
        const auto deadline = pacer.Reserve(*locals[writer], now, cost, overhead);
        const auto sleep = axiom::detail::CompensatedPaceSleepNs(
            deadline > now ? deadline - now : 0, overhead, true);
        finished = std::max(finished, now + 2000 + (sleep ? sleep + overhead : 0));
        ready.emplace(now + 2000 + (sleep ? sleep + overhead : 0), writer);
    }
    const uint64_t ideal = operations * cost;
    std::cout << "writers=" << writers << " elapsed_ns=" << finished << " ideal_ns=" << ideal << '\n';
    Require(finished + 5 * overhead + writers * cost >= ideal &&
            finished <= ideal + 5 * overhead + writers * cost,
            "batched pacing lost aggregate rate");
    // Keep all other leases alive but idle. Their unused reservations cannot
    // keep a continuing writer below the same aggregate target.
    uint64_t now = Peer::Read(pacer).clock;
    const uint64_t start = now;
    for (uint64_t i = 0; i < operations; ++i) {
        const auto deadline = pacer.Reserve(*locals.front(), now, cost, overhead);
        const auto sleep = axiom::detail::CompensatedPaceSleepNs(
            deadline > now ? deadline - now : 0, overhead, true);
        now += 100 + (sleep ? sleep + overhead : 0);
    }
    Require(now - start <= ideal + 5 * overhead + writers * cost &&
            now - start + 5 * overhead + writers * cost >= ideal,
            "idle writers stranded aggregate capacity");
}
}
int main() {
    try {
        Accounting(); IndependentProgress(); ExhaustedAndIdleProgress(); PausedRefillAndIdleReset();
        ConcurrentAccounting(); ExactAndLifetime();
        for (size_t writers : {size_t{8}, size_t{16}, size_t{96}}) RateAndIdleWriters(writers);
        std::cout << "PASS batched pacing accounting, concurrency, rate, idle and lifetime\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
