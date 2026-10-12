#include "snapshot_mutation_gate.h"
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

int main() {
    using namespace std::chrono_literals;
    try {
        axiom::SnapshotMutationGate gate;
        auto first = gate.TryCompaction();
        if (!first.owns_lock()) throw std::runtime_error("initial filter refused");
        std::promise<void> second_entered, finish_second;
        auto finish = finish_second.get_future();
        auto second = std::async(std::launch::async, [&] {
            auto lock = gate.TryCompaction();
            if (!lock.owns_lock()) throw std::runtime_error("independent filter job serialized");
            second_entered.set_value(); finish.wait();
        });
        second_entered.get_future().wait();
        auto snapshot = std::async(std::launch::async, [&] { auto lock = gate.BeginSnapshot(); });
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (gate.WaitingSnapshots() == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const bool waiting = gate.WaitingSnapshots() == 1;
        auto later = std::async(std::launch::async, [&] { return gate.TryCompaction().owns_lock(); });
        const bool refused_later = !later.get();
        const bool before_first = snapshot.wait_for(0ms) != std::future_status::ready;
        first.unlock();
        const bool before_second = snapshot.wait_for(0ms) != std::future_status::ready;
        finish_second.set_value(); second.get(); snapshot.get();
        if (!waiting || !refused_later || !before_first || !before_second || gate.WaitingSnapshots() != 0)
            throw std::runtime_error("snapshot crossed an unpublished filter or was starved");
        auto exclusive = gate.BeginSnapshot();
        auto blocked = std::async(std::launch::async, [&] { return gate.TryCompaction().owns_lock(); });
        if (blocked.get()) throw std::runtime_error("filter crossed snapshot registration");
        exclusive.unlock();
        if (!gate.TryCompaction().owns_lock()) throw std::runtime_error("gate did not reopen");
        std::cout << "PASS concurrent filters, publication fence, snapshot priority and registration exclusion\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
