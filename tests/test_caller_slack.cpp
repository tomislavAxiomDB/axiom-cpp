#include "caller_slack.h"

#include <chrono>
#include <iostream>
#include <new>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#if AXIOM_TEST_WRAP_CLOCK
namespace {
std::atomic<uint64_t> clock_reads{0};
}
extern "C" int __real_clock_gettime(clockid_t, timespec*);
extern "C" int __wrap_clock_gettime(clockid_t clock, timespec* value) {
    clock_reads.fetch_add(1, std::memory_order_relaxed);
    return __real_clock_gettime(clock, value);
}
#endif

namespace {
using namespace std::chrono_literals;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Spin(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    volatile uint64_t x = 0;
    while (std::chrono::steady_clock::now() < end) x = x + 1;
}

void InterleavedOwners(bool timed) {
    axiom::CallerSlack a(timed), b(timed);
#if AXIOM_TEST_WRAP_CLOCK
    const auto before = clock_reads.load();
#endif
    {
        auto outer = a.Enter();
        {
            auto other = b.Enter();
            {
                auto nested = a.Enter();
                Require(a.Sum().active == 1 && b.Sum().active == 1,
                        "A/B/A counts each owner once");
                Require(a.Sum().calls == 0 && b.Sum().calls == 0,
                        "interleaved callers have not completed");
            }
            Require(a.Sum().active == 1 && a.Sum().calls == 0,
                    "nested A cannot finish the outer A call");
        }
        Require(a.Sum().active == 1 && b.Sum().active == 0 && b.Sum().calls == 1,
                "B completion leaves the outer A call active");
    }
    Require(a.Sum().active == 0 && a.Sum().calls == 1,
            "A completes once after B");
#if AXIOM_TEST_WRAP_CLOCK
    Require(clock_reads.load() - before == (timed ? 8u : 0u),
            "cross-owner nesting adds no clocks to either outer interval");
#endif
    try {
        auto outer = a.Enter();
        auto other = b.Enter();
        auto nested = a.Enter();
        throw 1;
    } catch (int) {}
    Require(a.Sum().active == 0 && b.Sum().active == 0 &&
            a.Sum().calls == 2 && b.Sum().calls == 2,
            "exception unwinding releases each interleaved owner once");
}

void MovedAndEarlyOuterExit(bool timed) {
    using Scope = axiom::CallerSlack::Scope;
    axiom::CallerSlack a(timed), b(timed);
    std::optional<Scope> outer(a.Enter());
    std::optional<Scope> other(b.Enter());
    std::optional<Scope> nested(a.Enter());
    std::optional<Scope> moved;
    moved.emplace(std::move(*outer));
    outer.reset();
    Require(a.Sum().active == 1 && b.Sum().active == 1,
            "moving an outer frame preserves both live owners");
    moved.reset();
    Require(a.Sum().active == 1 && a.Sum().calls == 0,
            "early outer destruction leaves the nested caller active");
    auto tail = std::move(*nested);
    nested.reset();
    other.reset();
    Require(a.Sum().active == 1 && b.Sum().active == 0 && b.Sum().calls == 1,
            "removing an interior owner preserves the moved live tail");
    // The last A scope moves once more and releases the original interval.
    { auto final = std::move(tail); }
    Require(a.Sum().active == 0 && a.Sum().calls == 1,
            "last moved nested scope completes the original interval once");
}

void IndependentOwnerThreads() {
    axiom::CallerSlack a(false), b(false);
    std::atomic<unsigned> entered{0};
    std::atomic<bool> release{false};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 8; ++i) threads.emplace_back([&] {
        auto outer = a.Enter();
        auto other = b.Enter();
        auto nested = a.Enter();
        entered.fetch_add(1, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    });
    while (entered.load(std::memory_order_acquire) != 8) std::this_thread::yield();
    const auto held_a = a.Sum(), held_b = b.Sum();
    release.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();
    Require(held_a.active == 8 && held_b.active == 8 &&
            held_a.calls == 0 && held_b.calls == 0,
            "each thread is counted once for each held owner");
    Require(a.Sum().active == 0 && b.Sum().active == 0 &&
            a.Sum().calls == 8 && b.Sum().calls == 8,
            "both owners receive every thread's completion");
}

void ReusedInstanceAddress() {
    alignas(axiom::CallerSlack) unsigned char storage[sizeof(axiom::CallerSlack)];
    auto* first = new (storage) axiom::CallerSlack;
    { auto call = first->Enter(); }
    first->~CallerSlack();
    auto* second = new (storage) axiom::CallerSlack;
    { auto call = second->Enter(); }
    const auto totals = second->Sum();
    second->~CallerSlack();
    Require(totals.active == 0 && totals.calls == 1 && totals.outside_ns == 0,
            "a reused database address cannot inherit the former instance's timing");
}

void CountsWithoutTiming() {
    axiom::CallerSlack counts(false);
    Require(!counts.MeasuresTime(), "pressure accounting does not measure time");
#if AXIOM_TEST_WRAP_CLOCK
    const uint64_t before = clock_reads.load();
#endif
    {
        auto outer = counts.Enter();
        Require(counts.Sum().active == 1, "untimed caller is active");
        {
            auto nested = counts.Enter();
            auto moved = std::move(nested);
            Require(counts.Sum().active == 1, "untimed nested scope counts once");
        }
        Require(counts.Sum().active == 1 && counts.Sum().calls == 0,
                "nested exit does not finish the caller");
        auto moved = std::move(outer);
    }
    try {
        auto caller = counts.Enter();
        throw 1;
    } catch (int) {}
    auto totals = counts.Sum();
    Require(totals.calls == 2 && totals.active == 0,
            "untimed moved and throwing scopes release exactly once");
    Require(totals.inside_ns == 0 && totals.outside_ns == 0 && totals.outside_cpu_ns == 0,
            "unmeasured intervals are not fabricated");
#if AXIOM_TEST_WRAP_CLOCK
    Require(clock_reads.load() == before, "pressure caller accounting must not read clocks");
#endif
    // Hold all callers inside at once, so a transient active count cannot pass
    // merely because every thread has already returned.
    std::atomic<unsigned> entered{0};
    std::atomic<bool> release{false};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 8; ++i) threads.emplace_back([&] {
        auto caller = counts.Enter();
        entered.fetch_add(1, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    });
    while (entered.load(std::memory_order_acquire) != 8) std::this_thread::yield();
    const auto held = counts.Sum();
    release.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();
    Require(held.active == 8 && held.calls == 2 && counts.Sum().active == 0 &&
            counts.Sum().calls == 10, "untimed active gauge and completions stay exact");

    axiom::CallerSlack timed;
    Require(timed.MeasuresTime(), "legacy timing remains enabled");
#if AXIOM_TEST_WRAP_CLOCK
    const auto timed_before = clock_reads.load();
#endif
    { auto outer = timed.Enter(); auto nested = timed.Enter(); }
#if AXIOM_TEST_WRAP_CLOCK
    Require(clock_reads.load() - timed_before == 4,
            "timed outer call keeps its four clocks; nesting adds none");
#endif
    Require(timed.Sum().calls == 1 && timed.Sum().outside_ns == 0,
            "a timed instance cannot inherit an untimed instance's interval");
}
}  // namespace

int main() {
    try {
        InterleavedOwners(false);
        InterleavedOwners(true);
        MovedAndEarlyOuterExit(false);
        MovedAndEarlyOuterExit(true);
        IndependentOwnerThreads();
        ReusedInstanceAddress();
        CountsWithoutTiming();
        axiom::CallerSlack slack;
        // First call on a thread has no previous exit: nothing outside yet.
        { auto s = slack.Enter(); Spin(5ms); }
        auto t = slack.Sum();
        Require(t.calls == 1 && t.outside_ns == 0 && t.inside_ns >= 5000000, "first call");

        // Sleeping between calls is idle (not CPU); spinning is caller CPU.
        std::this_thread::sleep_for(50ms);
        { auto s = slack.Enter(); }
        Spin(50ms);
        { auto s = slack.Enter(); }
        t = slack.Sum();
        Require(t.calls == 3, "three outermost calls");
        Require(t.outside_ns >= 100000000, "outside wall covers both gaps");
        Require(t.outside_cpu_ns >= 40000000 && t.outside_cpu_ns <= 70000000,
                "only the spin is caller CPU");
        const uint64_t idle = t.outside_ns - t.outside_cpu_ns;
        Require(idle >= 40000000 && idle <= 80000000, "the sleep is idle");

        // Nested calls count once and do not end the outer interval; the
        // live gauge counts the caller inside exactly once until it leaves.
        Require(slack.Sum().active == 0, "no caller inside between calls");
        {
            auto outer = slack.Enter();
            Require(slack.Sum().active == 1, "outer call is inside");
            { auto inner = slack.Enter(); Require(slack.Sum().active == 1, "nested inside once"); }
            Require(slack.Sum().active == 1, "still inside after nested exit");
            Spin(2ms);
        }
        Require(slack.Sum().calls == 4 && slack.Sum().active == 0, "nested call counted once");

        // Several threads land in separate slots and sum exactly.
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; ++i)
            threads.emplace_back([&] { for (int k = 0; k < 1000; ++k) { auto s = slack.Enter(); } });
        for (auto& th : threads) th.join();
        Require(slack.Sum().calls == 4 + 8000 && slack.Sum().active == 0, "per-thread slots sum");

        // A second instance on the same thread never inherits the first's exit.
        axiom::CallerSlack other;
        { auto s = other.Enter(); }
        Require(other.Sum().outside_ns == 0, "fresh instance has no stale interval");
        std::cout << "caller slack: idle/cpu split, nesting, threads, instances PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "caller slack: " << e.what() << '\n';
        return 1;
    }
}
