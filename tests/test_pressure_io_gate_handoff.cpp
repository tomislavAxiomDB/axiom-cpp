// Race the final selector's retirement against the only arriving request.
// There is deliberately no later I/O or producer to rescue a lost wakeup.
#include "pressure_io_gate.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace axiom {
struct PressureIoGateTestPeer {
    static bool Hold(PressureIoGate& gate) { return gate.TryOwn(); }
    static void Release(PressureIoGate& gate) { gate.PassSelection(); }
    static bool Stranded(const PressureIoGate& gate) {
        return gate.selecting_.load() == PressureIoGate::kIdle &&
               gate.arrivals_.load() != nullptr;
    }
};
}  // namespace axiom

int main() {
    using Gate = axiom::PressureIoGate;
    using Peer = axiom::PressureIoGateTestPeer;
    constexpr unsigned rounds = 500000;
    Gate gate;
    std::atomic<unsigned> start{0}, completed{0};
    std::atomic<int> sleepers{0};
    std::thread producer([&] {
        for (unsigned round = 1; round <= rounds; ++round) {
            while (start.load(std::memory_order_acquire) != round) {}
            gate.Acquire(static_cast<Gate::Pipe>(round % Gate::kPipes), 1,
                [] { return Gate::Weights{{1, 1, 1, 1}}; },
                [&](bool waiting) { sleepers.fetch_add(waiting ? 1 : -1); });
            completed.store(round, std::memory_order_release);
        }
    });
    for (unsigned round = 1; round <= rounds; ++round) {
        if (!Peer::Hold(gate)) {
            std::cerr << "FAIL selector remained owned after admission\n";
            std::exit(1);
        }
        start.store(round, std::memory_order_release);
        Peer::Release(gate);
        // Check the deadline only after spinning: a clock read on every race
        // would add synchronization/delay unrelated to the handoff being tested.
        unsigned spins = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (completed.load(std::memory_order_acquire) != round) {
            if (++spins % 65536 == 0 && std::chrono::steady_clock::now() >= deadline) {
                std::cerr << "FAIL admission did not complete: round=" << round
                          << " idle_with_arrival=" << Peer::Stranded(gate)
                          << " sleepers=" << sleepers.load() << '\n';
                std::exit(1);
            }
        }
    }
    producer.join();
    if (sleepers.load() != 0 || Peer::Stranded(gate)) return 1;
    std::cout << "PASS " << rounds << " final-selector/arrival races\n";
}
