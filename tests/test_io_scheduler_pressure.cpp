#include "io_account.h"

#include <atomic>
#include <iostream>
#include <thread>

int main() {
    constexpr size_t kReadBytes = 1u << 20;
    constexpr size_t kWriteBytes = 64u << 10;

    {
    axiom::IoScheduler scheduler(1);

    const auto held = scheduler.Acquire(axiom::IoAccount::kWalWrite,
                                        kWriteBytes);
    scheduler.SetPipelinePressure(/*tier_pressure=*/0,
                                  /*flush_pressure=*/200);

    std::atomic<int> order{0};
    std::atomic<int> flush_order{0};
    std::atomic<int> compact_order{0};
    std::thread compact([&] {
        const auto ticket = scheduler.Acquire(
            axiom::IoAccount::kCompactRead, kReadBytes);
        compact_order.store(order.fetch_add(1) + 1, std::memory_order_release);
        scheduler.Complete(ticket, 1000000, kReadBytes);
    });
    std::thread flush([&] {
        const auto ticket = scheduler.Acquire(
            axiom::IoAccount::kFlushWrite, kWriteBytes);
        flush_order.store(order.fetch_add(1) + 1, std::memory_order_release);
        scheduler.Complete(ticket, 1000000, kWriteBytes);
    });

    // Wait until both requests are visible to the scheduler before returning
    // the held slot, making the pressure decision deterministic.
    for (;;) {
        const auto stats = scheduler.GetStats();
        if (stats.classes[axiom::IoAccount::kCompactRead].queued == 1 &&
            stats.classes[axiom::IoAccount::kFlushWrite].queued == 1)
            break;
        std::this_thread::yield();
    }
    scheduler.Complete(held, 1000000, kWriteBytes);
    compact.join();
    flush.join();

    if (flush_order.load(std::memory_order_acquire) != 1 ||
        compact_order.load(std::memory_order_acquire) != 2) {
        std::cerr << "flush pressure did not receive the next available slot\n";
        return 1;
    }
    }

    // With tier work waiting in both stages, the output stage must drain before
    // another input read feeds it.  Both requests still complete.
    {
    axiom::IoScheduler scheduler(1);
    const auto held = scheduler.Acquire(axiom::IoAccount::kWalWrite,
                                        kWriteBytes);
    scheduler.SetPipelinePressure(/*tier_pressure=*/200,
                                  /*flush_pressure=*/0);
    std::atomic<int> order{0};
    std::atomic<int> read_order{0};
    std::atomic<int> write_order{0};
    std::thread read([&] {
        const auto ticket = scheduler.Acquire(
            axiom::IoAccount::kCompactRead, kReadBytes);
        read_order.store(order.fetch_add(1) + 1, std::memory_order_release);
        scheduler.Complete(ticket, 1000000, kReadBytes);
    });
    std::thread write([&] {
        const auto ticket = scheduler.Acquire(
            axiom::IoAccount::kCompactWrite, kWriteBytes);
        write_order.store(order.fetch_add(1) + 1, std::memory_order_release);
        scheduler.Complete(ticket, 1000000, kWriteBytes);
    });
    for (;;) {
        const auto stats = scheduler.GetStats();
        if (stats.classes[axiom::IoAccount::kCompactRead].queued == 1 &&
            stats.classes[axiom::IoAccount::kCompactWrite].queued == 1)
            break;
        std::this_thread::yield();
    }
    scheduler.Complete(held, 1000000, kWriteBytes);
    read.join();
    write.join();
    if (write_order.load(std::memory_order_acquire) != 1 ||
        read_order.load(std::memory_order_acquire) != 2) {
        std::cerr << "compaction input overfed its pending output stage\n";
        return 1;
    }
    }
    std::cout << "pressure-balanced I/O scheduler test passed\n";
    return 0;
}
