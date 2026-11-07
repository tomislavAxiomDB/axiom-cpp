#pragma once

#include "axiom/options.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace background_fixture {
inline axiom::Options Options() {
    // Existing small WAL-on directory correctness geometry. Not a benchmark.
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
class SstWriteFault;
inline std::mutex current_mutex;
inline SstWriteFault* current = nullptr;
// Refuse the syscall before it accepts bytes. The real writer retains its
// exact buffer and retries it; this does not simulate an ambiguous fsync.
class SstWriteFault {
public:
    explicit SstWriteFault(std::string directory) : prefix_(std::move(directory) + "/") {
        std::lock_guard<std::mutex> lock(current_mutex);
        if (current) std::abort();
        current = this;
    }
    ~SstWriteFault() { Release(); std::lock_guard<std::mutex> lock(current_mutex); current = nullptr; }
    void Release() noexcept { armed_.store(false, std::memory_order_release); }
    bool Matches(int fd) noexcept {
        if (!armed_.load(std::memory_order_acquire)) return false;
        char link[64], path[4096];
        std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const auto size = ::readlink(link, path, sizeof(path));
        if (size < 4 || static_cast<size_t>(size) < prefix_.size() ||
            std::memcmp(path, prefix_.data(), prefix_.size()) ||
            std::memcmp(path + size - 4, ".sst", 4)) return false;
        refused.fetch_add(1, std::memory_order_release);
        return true;
    }
    std::atomic<unsigned> refused{0};
private:
    const std::string prefix_;
    std::atomic<bool> armed_{true};
};
inline bool Refuse(int fd) noexcept {
    std::lock_guard<std::mutex> lock(current_mutex);
    return current && current->Matches(fd);
}
template <typename Predicate> void Wait(Predicate predicate, const char* reason) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= until) throw std::runtime_error(reason);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
template <typename Result> struct Drain {
    SstWriteFault& fault;
    std::future<Result>& future;
    ~Drain() { fault.Release(); if (future.valid()) future.wait(); }
};
template <typename Result> Drain(SstWriteFault&, std::future<Result>&) -> Drain<Result>;
} // namespace background_fixture
