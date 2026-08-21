#include "io_account.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: io_scheduler_direct_probe THREADS TOTAL_OPS FILE\n";
        return 2;
    }
    const unsigned threads = std::stoul(argv[1]);
    const uint64_t total_ops = std::stoull(argv[2]);
    const int fd = ::open(argv[3], O_RDONLY | O_DIRECT);
    if (fd < 0) {
        perror("open");
        return 2;
    }
    const uint64_t blocks = static_cast<uint64_t>(::lseek(fd, 0, SEEK_END)) / 4096;
    std::atomic<unsigned> ready{0};
    std::atomic<bool> start{false};
    std::atomic<uint64_t> failures{0};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            void* allocation = nullptr;
            if (posix_memalign(&allocation, 4096, 4096) != 0) std::abort();
            uint64_t random = 0x9e3779b97f4a7c15ULL ^
                              (t + 1) * 0xd1b54a32d192ed03ULL;
            const uint64_t count = total_ops / threads + (t < total_ops % threads);
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (uint64_t i = 0; i < count; ++i) {
                random ^= random >> 12;
                random ^= random << 25;
                random ^= random >> 27;
                const off_t offset = static_cast<off_t>((random % blocks) * 4096);
                axiom::IoScope io(axiom::IoAccount::kGetRead, 4096);
                const ssize_t moved = ::pread(fd, allocation, 4096, offset);
                io.Settle(moved);
                if (moved != 4096) failures.fetch_add(1, std::memory_order_relaxed);
            }
            free(allocation);
        });
    }
    while (ready.load(std::memory_order_acquire) != threads) std::this_thread::yield();
    const auto before = std::chrono::steady_clock::now();
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    const double wall = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - before).count();
    const auto stats = axiom::IoScheduler::Instance().GetStats();
    const auto& reads = stats.classes[axiom::IoAccount::kGetRead];
    std::cout << "threads=" << threads << " ops=" << total_ops
              << " wall_s=" << wall << " iops=" << total_ops / wall
              << " limit=" << stats.slots
              << " productive=" << stats.productive_depth
              << " trial=" << stats.exploration_depth
              << " explorations=" << stats.depth_explorations
              << " service_us=" << static_cast<double>(reads.service_ns) / reads.grants / 1000.0
              << " wait_us=" << static_cast<double>(reads.queue_ns) / reads.grants / 1000.0
              << " avg_service_qd=" << static_cast<double>(reads.service_ns) / (wall * 1e9)
              << " avg_waiters=" << static_cast<double>(reads.queue_ns) / (wall * 1e9)
              << " failures=" << failures.load() << '\n';
    ::close(fd);
    return failures.load() == 0 ? 0 : 1;
}
