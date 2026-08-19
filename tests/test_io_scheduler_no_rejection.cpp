#include "io_account.h"

#include <array>
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    axiom::IoScheduler scheduler(1);
    constexpr int kPerClass = 8;
    constexpr size_t kBytes = 64u << 10;
    std::atomic<bool> start{false};
    std::atomic<int> completed{0};
    std::vector<std::thread> threads;

    for (int c = 0; c < axiom::IoAccount::kNumClasses; ++c) {
        for (int n = 0; n < kPerClass; ++n) {
            threads.emplace_back([&, c] {
                while (!start.load(std::memory_order_acquire))
                    std::this_thread::yield();
                const auto io_class = static_cast<axiom::IoAccount::Class>(c);
                const auto ticket = scheduler.Acquire(io_class, kBytes);
                scheduler.Complete(ticket, 100000, kBytes);
                completed.fetch_add(1, std::memory_order_release);
            });
        }
    }

    start.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();

    const int expected = kPerClass * axiom::IoAccount::kNumClasses;
    if (completed.load(std::memory_order_acquire) != expected) {
        std::cerr << "an I/O request failed to complete\n";
        return 1;
    }
    const auto stats = scheduler.GetStats();
    uint64_t grants = 0;
    for (const auto& state : stats.classes) {
        grants += state.grants;
        if (state.queued != 0 || state.inflight != 0) {
            std::cerr << "scheduler retained a completed request\n";
            return 1;
        }
    }
    if (grants != static_cast<uint64_t>(expected)) {
        std::cerr << "scheduler grant count does not match submitted requests\n";
        return 1;
    }
    std::cout << "no-rejection I/O scheduler test passed\n";
    return 0;
}
