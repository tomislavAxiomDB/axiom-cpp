#include "handle_table.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    HandleTable table;
    constexpr std::size_t kHandles = 65536;
    constexpr std::size_t kWorkers = 8;
    constexpr std::size_t kWorkerHandles = kHandles / kWorkers;
    constexpr std::uint64_t kMaximumStranded = kWorkers * 256;
    constexpr std::uint64_t kFirstValue = 1;
    constexpr std::uint64_t kSecondValue = 2;

    std::vector<std::uint64_t> first(kHandles);
    for (auto& handle : first) handle = table.insert(kFirstValue);
    const std::uint64_t first_max = table.max_issued_handle();
    const std::uint64_t recycled_before = table.recycled_allocations();

    std::atomic<bool> retire_ok{true};
    std::vector<std::thread> retire_workers;
    for (std::size_t worker = 0; worker < kWorkers; ++worker) {
        retire_workers.emplace_back([&, worker] {
            const std::size_t begin = worker * kWorkerHandles;
            const std::size_t end = begin + kWorkerHandles;
            for (std::size_t i = begin; i < end; ++i) {
                std::uint64_t value = 0;
                if (!table.lookup_and_remove(first[i], &value) ||
                    value != kFirstValue) {
                    retire_ok.store(false, std::memory_order_relaxed);
                    return;
                }
                table.recycle_index(first[i]);
            }
        });
    }
    for (auto& worker : retire_workers) worker.join();
    if (!retire_ok.load(std::memory_order_relaxed) ||
        table.live_handles() != 0) {
        std::cerr << "cross-thread retirement failed\n";
        return 1;
    }

    // Allocate from a different thread. The retiring thread keeps at most one
    // small hot batch; all other ids must be available here instead of forcing
    // the high-water mark to grow by another complete population.
    std::vector<std::uint64_t> second(kHandles);
    std::vector<std::thread> allocate_workers;
    for (std::size_t worker = 0; worker < kWorkers; ++worker) {
        allocate_workers.emplace_back([&, worker] {
            const std::size_t begin = worker * kWorkerHandles;
            const std::size_t end = begin + kWorkerHandles;
            for (std::size_t i = begin; i < end; ++i)
                second[i] = table.insert(kSecondValue);
        });
    }
    for (auto& worker : allocate_workers) worker.join();

    std::vector<std::uint64_t> unique = second;
    std::sort(unique.begin(), unique.end());
    if (unique.front() == 0 ||
        std::adjacent_find(unique.begin(), unique.end()) != unique.end()) {
        std::cerr << "dense recycling returned duplicate handles\n";
        return 1;
    }
    for (const std::uint64_t handle : second) {
        std::uint64_t value = 0;
        if (!table.lookup(handle, &value) || value != kSecondValue) {
            std::cerr << "recycled handle publication failed\n";
            return 1;
        }
    }

    const std::uint64_t second_max = table.max_issued_handle();
    const std::uint64_t recycled =
        table.recycled_allocations() - recycled_before;
    if (second_max > first_max + kMaximumStranded ||
        recycled < kHandles - kMaximumStranded) {
        std::cerr << "cross-thread handles remained sparse: first_max="
                  << first_max << " second_max=" << second_max
                  << " recycled=" << recycled << '\n';
        return 1;
    }

    for (const std::uint64_t handle : second) {
        std::uint64_t value = 0;
        if (!table.lookup_and_remove(handle, &value) ||
            value != kSecondValue) {
            std::cerr << "recycled handle cleanup failed\n";
            return 1;
        }
        table.recycle_index(handle);
    }
    if (table.live_handles() != 0) {
        std::cerr << "dense handle ledger did not settle\n";
        return 1;
    }

    std::cout << "Handle table dense reuse test passed: first_max="
              << first_max << " second_max=" << second_max
              << " recycled=" << recycled << '\n';
    return 0;
}
