#include "rinne_rt.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Owned {
    uint64_t handle;
    std::vector<uint8_t> value;
};
Owned Allocate(size_t index, size_t bytes) {
    Owned result{rinne_halloc(bytes), std::vector<uint8_t>(bytes, static_cast<uint8_t>(index))};
    Require(result.handle != 0, "allocation failed");
    auto* data = rinne_pin_and_translate_v14(result.handle);
    Require(data != nullptr, "pin failed");
    std::memcpy(data, result.value.data(), bytes);
    rinne_release_v14(result.handle);
    return result;
}
void Check(const Owned& item) {
    auto* data = rinne_pin_and_translate_v14(item.handle);
    Require(data != nullptr, "unrelated handle disappeared");
    const bool same = std::memcmp(data, item.value.data(), item.value.size()) == 0;
    rinne_release_v14(item.handle);
    Require(same, "batch free changed an unrelated allocation");
}
}

int main() {
    try {
        rinne_memory_stats initial{}; rinne_get_memory_stats(&initial);
        std::vector<Owned> survivors;
        std::vector<rinne_free_item> dying;
        // Cross slab frontiers, interleaved owners, size classes and the large
        // descriptor path. Input order is deliberately opposite allocation.
        const std::array<size_t, 4> sizes{64, 1024, 8192, 256u << 10};
        for (size_t i = 0; i < 4096; ++i) {
            const size_t bytes = sizes[i % sizes.size()];
            auto item = Allocate(i, bytes);
            if (i % 17 == 0) survivors.push_back(std::move(item));
            else dying.push_back({item.handle, 0, reinterpret_cast<void*>(i)});
        }
        std::reverse(dying.begin(), dying.end());
        dying.push_back({0, 0, nullptr});
        auto* pinned = rinne_pin_and_translate_v14(survivors.front().handle);
        Require(pinned != nullptr, "unrelated pin failed");
        std::atomic<bool> stop{false};
        std::thread traffic([&] {
            size_t i = 0;
            while (!stop.load(std::memory_order_acquire)) {
                ++i;
                auto item = Allocate(i, sizes[i % 3]);
                Check(item); rinne_hfree(item.handle);
            }
        });
        rinne_prepare_frees(dying.data(), dying.size());
        for (const auto& item : dying) {
            if (item.handle) {
                const auto index = reinterpret_cast<uintptr_t>(item.context);
                auto* data = static_cast<uint8_t*>(rinne_pin_and_translate_v14(item.handle));
                Require(data && *data == static_cast<uint8_t>(index),
                        "preparing frees lost a handle, its context or its payload");
                rinne_release_v14(item.handle);
            }
            rinne_hfree(item.handle);
        }
        stop.store(true, std::memory_order_release); traffic.join();
        Require(std::memcmp(pinned, survivors.front().value.data(), survivors.front().value.size()) == 0,
                "batch free invalidated an unrelated pin");
        rinne_release_v14(survivors.front().handle);
        for (const auto& item : survivors) { Check(item); rinne_hfree(item.handle); }
        rinne_prepare_frees(nullptr, 0);
        rinne_trim();
        rinne_memory_stats final{}; rinne_get_memory_stats(&final);
        Require(final.handle_live == initial.handle_live && final.large_live_regions == initial.large_live_regions,
                "batch free leaked live allocations");
        std::cout << "batch free preserves unrelated data, pins, concurrent traffic and accounting\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
