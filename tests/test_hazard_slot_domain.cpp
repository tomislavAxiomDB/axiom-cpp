#include "hazard_slot_domain.h"

#include <atomic>
#include <cstddef>
#include <iostream>
#include <thread>
#include <vector>

namespace {

constexpr size_t kThreads = 160;

bool RunCohort(axiom::HazardSlotDomain<int>& domain, int* target,
               bool verify_unique) {
    std::atomic<size_t> ready{0};
    std::atomic<bool> release{false};
    std::vector<size_t> ordinals(kThreads);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (size_t i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            axiom::HazardSlotDomain<int>::Lease lease;
            auto& slot = domain.Acquire(lease);
            ordinals[i] = slot.ordinal;
            slot.value.store(target, std::memory_order_release);
            ready.fetch_add(1, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            slot.value.store(nullptr, std::memory_order_release);
        });
    }

    while (ready.load(std::memory_order_acquire) != kThreads) {
        std::this_thread::yield();
    }

    if (verify_unique) {
        std::vector<bool> seen(kThreads, false);
        for (const size_t ordinal : ordinals) {
            if (ordinal >= kThreads || seen[ordinal]) {
                std::cerr << "live hazard leases reused ordinal " << ordinal
                          << '\n';
                release.store(true, std::memory_order_release);
                for (auto& thread : threads) thread.join();
                return false;
            }
            seen[ordinal] = true;
        }
    }

    std::atomic<bool> waiter_started{false};
    std::atomic<bool> drained{false};
    std::thread waiter([&] {
        waiter_started.store(true, std::memory_order_release);
        domain.WaitFor(target);
        drained.store(true, std::memory_order_release);
    });
    while (!waiter_started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    // At least one live announcement remains, so WaitFor must not return.
    for (size_t i = 0; i < 1000; ++i) std::this_thread::yield();
    if (drained.load(std::memory_order_acquire)) {
        std::cerr << "retirement ignored a live hazard announcement\n";
        release.store(true, std::memory_order_release);
        for (auto& thread : threads) thread.join();
        waiter.join();
        return false;
    }

    release.store(true, std::memory_order_release);
    for (auto& thread : threads) thread.join();
    waiter.join();
    if (!drained.load(std::memory_order_acquire)) {
        std::cerr << "retirement did not drain after hazards cleared\n";
        return false;
    }
    return true;
}

}  // namespace

int main() {
    axiom::HazardSlotDomain<int> domain;
    int target = 0;

    if (!RunCohort(domain, &target, /*verify_unique=*/true)) return 1;
    if (domain.RegisteredSlotCount() != kThreads) {
        std::cerr << "expected " << kThreads << " registered slots, got "
                  << domain.RegisteredSlotCount() << '\n';
        return 1;
    }

    // Exited threads return their slots. A second equally large cohort must
    // reuse them instead of growing the registry without bound.
    if (!RunCohort(domain, &target, /*verify_unique=*/false)) return 1;
    if (domain.RegisteredSlotCount() != kThreads) {
        std::cerr << "slot registry grew instead of recycling: "
                  << domain.RegisteredSlotCount() << '\n';
        return 1;
    }

    std::cout << "dynamic hazard slot test passed\n";
    return 0;
}
