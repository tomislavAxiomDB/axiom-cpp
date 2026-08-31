#include "pool_allocator.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

namespace {

using Payload = std::array<uint64_t, 8>;

Payload MakePayload(size_t index) {
    Payload payload{};
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = UINT64_C(0x9e3779b97f4a7c15) * (index + 1) ^
                     UINT64_C(0xd6e8feb86659fd93) * (i + 1);
    }
    return payload;
}

}  // namespace

int main() {
    axiom::PoolAllocator pool;
    constexpr size_t kAllocations = 2048;
    constexpr size_t kSecondSlab = 1024;
    constexpr size_t kWarmupThreads = 240;
    constexpr size_t kBurstThreads = 32;

    std::vector<axiom::PoolAllocator::Handle> handles;
    handles.reserve(kAllocations);
    for (size_t i = 0; i < kAllocations; ++i) {
        const Payload payload = MakePayload(i);
        const auto handle = pool.AllocateInit(sizeof(payload), payload.data(),
                                              sizeof(payload));
        if (handle == axiom::PoolAllocator::kNull) {
            std::cerr << "allocation failed at " << i << '\n';
            return 1;
        }
        handles.push_back(handle);
    }

    const uint32_t payload_class =
        axiom::PoolHandleWord::smallest_class_at_least(sizeof(Payload));
    const auto geometry = pool.GetDiag(payload_class);
    const size_t expected_reverse_bytes =
        static_cast<size_t>(geometry.blocks_per_slab) *
        sizeof(axiom::PoolAllocator::ReverseHandle);
    if (geometry.rev_bytes_per_slab != expected_reverse_bytes ||
        sizeof(axiom::PoolAllocator::ReverseHandle) != sizeof(uint32_t)) {
        std::cerr << "reverse-map geometry is not one 32-bit handle per block: got "
                  << geometry.rev_bytes_per_slab << " expected "
                  << expected_reverse_bytes << '\n';
        return 1;
    }

    // Every fresh thread frees a block in slab 1 while slab 0 remains the
    // donor. The former registry assigned each such thread a permanent,
    // monotonically increasing ID into a fixed 256-element array.
    for (size_t i = 0; i < kWarmupThreads; ++i) {
        std::thread worker([&, i] { pool.Deallocate(handles[kSecondSlab + i]); });
        worker.join();
    }

    // Cross the old 256-ID boundary concurrently so several workers would
    // write beyond the registry before any one of them happened to overwrite
    // the adjacent counter and mask the defect.
    std::atomic<size_t> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> burst;
    burst.reserve(kBurstThreads);
    for (size_t i = 0; i < kBurstThreads; ++i) {
        burst.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            pool.Deallocate(handles[kSecondSlab + kWarmupThreads + i]);
        });
    }
    while (ready.load(std::memory_order_acquire) != kBurstThreads)
        std::this_thread::yield();
    go.store(true, std::memory_order_release);
    for (auto& worker : burst) worker.join();

    const size_t freed_begin = kSecondSlab;
    const size_t freed_end = kSecondSlab + kWarmupThreads + kBurstThreads;
    for (size_t i = 0; i < handles.size(); ++i) {
        if (i >= freed_begin && i < freed_end) continue;
        Payload actual{};
        const auto read = pool.Read(handles[i], 0, 0, sizeof(actual), actual.data());
        if (!read.ok || actual != MakePayload(i)) {
            std::cerr << "surviving allocation corrupted at " << i << '\n';
            return 1;
        }
    }

    std::cout << "Rinne scan-slot reuse test passed\n";
    return 0;
}
