#include "caller_slack.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Spin(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    volatile uint64_t x = 0;
    while (std::chrono::steady_clock::now() < end) x = x + 1;
}
}  // namespace

int main() {
    try {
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
