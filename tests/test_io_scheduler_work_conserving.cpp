#include "io_account.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    axiom::IoScheduler scheduler(2);
    constexpr size_t kBytes = 1u << 20;

    const auto first = scheduler.Acquire(axiom::IoAccount::kCompactRead, kBytes);
    const auto second = scheduler.Acquire(axiom::IoAccount::kFlushWrite, kBytes);
    if (!first.valid || !second.valid) return 1;

    std::atomic<bool> third_granted{false};
    std::thread third([&] {
        const auto ticket = scheduler.Acquire(
            axiom::IoAccount::kCompactRead, kBytes);
        third_granted.store(true, std::memory_order_release);
        scheduler.Complete(ticket, 1000000, kBytes);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (third_granted.load(std::memory_order_acquire)) {
        std::cerr << "scheduler exceeded its issuance capacity\n";
        scheduler.Complete(first, 1000000, kBytes);
        scheduler.Complete(second, 1000000, kBytes);
        third.join();
        return 1;
    }

    scheduler.Complete(first, 1000000, kBytes);
    third.join();
    scheduler.Complete(second, 1000000, kBytes);

    const auto stats = scheduler.GetStats();
    const auto& reads = stats.classes[axiom::IoAccount::kCompactRead];
    const auto& flushes = stats.classes[axiom::IoAccount::kFlushWrite];
    if (reads.grants != 2 || flushes.grants != 1 || reads.queued != 0 ||
        reads.inflight != 0 || flushes.inflight != 0 || reads.queue_ns == 0) {
        std::cerr << "work-conserving scheduler lost or stranded a request\n";
        return 1;
    }
    std::cout << "work-conserving I/O scheduler test passed\n";
    return 0;
}
