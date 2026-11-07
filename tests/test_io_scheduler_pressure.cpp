#include "io_account.h"

#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    constexpr size_t kWriteBytes = 64u << 10;

    // Reads and writes have no sequencing rule, pipeline-specific weighting, or
    // independent concurrency caps. Whichever class has more operations queued
    // gets the larger share of shared issue capacity. Exercise both directions.
    auto expect_deeper_queue_first = [&](axiom::IoAccount::Class read_class,
                                         int read_count,
                                         axiom::IoAccount::Class write_class,
                                         int write_count,
                                         int expected_class) {
        axiom::IoScheduler scheduler(1);
        axiom::IoScheduler::PressurePipeline pipeline;
        scheduler.RegisterPressurePipeline(pipeline, nullptr, 0, nullptr);
        const auto held = scheduler.Acquire(axiom::IoAccount::kWalWrite,
                                            kWriteBytes);
        // Opposing telemetry must not override actual queue depth.
        pipeline.SetPipelinePressure(/*tier_pressure=*/0,
                                      /*flush_pressure=*/200);
        std::atomic<int> first_class{-1};
        std::vector<std::thread> workers;
        auto submit = [&](axiom::IoAccount::Class io_class) {
            workers.emplace_back([&, io_class] {
                const auto ticket = scheduler.Acquire(io_class, kWriteBytes);
                int unset = -1;
                first_class.compare_exchange_strong(
                    unset, static_cast<int>(io_class),
                    std::memory_order_acq_rel);
                scheduler.Complete(ticket, 1000000, kWriteBytes);
            });
        };
        for (int i = 0; i < read_count; ++i)
            submit(read_class);
        for (int i = 0; i < write_count; ++i)
            submit(write_class);
        for (;;) {
            const auto stats = scheduler.GetStats();
            if (stats.classes[read_class].queued ==
                    static_cast<uint64_t>(read_count) &&
                stats.classes[write_class].queued ==
                    static_cast<uint64_t>(write_count))
                break;
            std::this_thread::yield();
        }
        scheduler.Complete(held, 1000000, kWriteBytes);
        for (auto& worker : workers) worker.join();
        return first_class.load(std::memory_order_acquire) == expected_class;
    };
    if (!expect_deeper_queue_first(
            axiom::IoAccount::kCompactRead, 3,
            axiom::IoAccount::kFlushWrite, 1,
            static_cast<int>(axiom::IoAccount::kCompactRead)) ||
        !expect_deeper_queue_first(
            axiom::IoAccount::kCompactRead, 1,
            axiom::IoAccount::kCompactWrite, 3,
            static_cast<int>(axiom::IoAccount::kCompactWrite))) {
        std::cerr << "deeper I/O queue did not receive shared capacity\n";
        return 1;
    }
    std::cout << "pressure-balanced I/O scheduler test passed\n";
    return 0;
}
