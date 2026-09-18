#include "published_route_sort.h"
#include "../tests/support/published_route_sort_v38.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <sys/resource.h>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
struct Buffers { std::vector<uint64_t> hashes; std::vector<uint8_t> masks; };
struct Result { double cpu = 0; long faults = 0; bool valid = false; };

static uint8_t Mask(uint64_t h, size_t byte) {
    h ^= UINT64_C(0x9e3779b97f4a7c15) * (byte + 1);
    h ^= h >> 30; h *= UINT64_C(0xbf58476d1ce4e5b9);
    h ^= h >> 27; h *= UINT64_C(0x94d049bb133111eb);
    return uint8_t(h ^ (h >> 31));
}
static double Cpu(const rusage& r) {
    return double(r.ru_utime.tv_sec) + double(r.ru_stime.tv_sec) +
        (r.ru_utime.tv_usec + r.ru_stime.tv_usec) * 1e-6;
}
// Preserve runtime width/prefix arguments, as in the real relocation caller.
__attribute__((noinline)) static void Before(
    uint64_t* h, uint8_t* m, size_t n, size_t width, unsigned prefix) {
    v38_sort_reference::SortPublishedRecordsInPlace(h, m, n, width, true, prefix);
}
__attribute__((noinline)) static void After(
    uint64_t* h, uint8_t* m, size_t n, size_t width, unsigned prefix) {
    axiom::detail::SortPublishedRecordsInPlace(h, m, n, width, true, prefix);
}

int main(int argc, char** argv) {
    const size_t workers = argc > 1 ? std::stoull(argv[1]) : 32;
    const size_t n = argc > 2 ? std::stoull(argv[2]) : 1048576;
    const unsigned prefix = argc > 3 ? std::stoul(argv[3]) : 9;
    const size_t width = argc > 4 ? std::stoull(argv[4]) : 1;
    if (workers == 0 || workers > 32 || n < 2 || n > 4194304 || prefix > 63 ||
        width > 9 || workers * n * (8 + width) + n * (16 + width) > (UINT64_C(768) << 20))
        throw std::invalid_argument("bounded diagnostic arguments required");
    Buffers input;
    input.hashes.resize(n); input.masks.resize(n * width);
    std::mt19937_64 rng(0x8731401);
    for (size_t i = 0; i < n; ++i) {
        input.hashes[i] = rng() >> prefix;
        for (size_t b = 0; b < width; ++b) input.masks[i * width + b] = Mask(input.hashes[i], b);
    }
    auto expected = input.hashes;
    std::sort(expected.begin(), expected.end());
    std::vector<Buffers> data(workers);
    std::cout << "workers=" << workers << " records_per_worker=" << n
              << " prefix=" << prefix << " mask_bytes=" << width
              << " order=before,after,after,before verification_outside_timing=1\n";
    for (int round = 0; round < 4; ++round) {
        const bool candidate = round == 1 || round == 2;
        // Populate/touch every data page before releasing the timed cohort.
        for (auto& d : data) d = input;
        std::mutex mutex;
        std::condition_variable cv;
        size_t ready = 0, done = 0;
        bool start = false, verify = false;
        std::vector<Result> results(workers);
        std::vector<std::thread> threads;
        for (size_t i = 0; i < workers; ++i) threads.emplace_back([&, i] {
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++ready; cv.notify_all();
                cv.wait(lock, [&] { return start; });
            }
            rusage first{}, last{};
            getrusage(RUSAGE_THREAD, &first);
            (candidate ? After : Before)(data[i].hashes.data(), data[i].masks.data(), n, width, prefix);
            getrusage(RUSAGE_THREAD, &last);
            results[i].cpu = Cpu(last) - Cpu(first);
            results[i].faults = last.ru_minflt - first.ru_minflt;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++done; cv.notify_all();
                // No early finisher runs verification alongside timed peers.
                cv.wait(lock, [&] { return verify; });
            }
            bool valid = data[i].hashes == expected;
            for (size_t at = 0; at < n && valid; ++at)
                for (size_t b = 0; b < width; ++b)
                    valid &= data[i].masks[at * width + b] == Mask(data[i].hashes[at], b);
            results[i].valid = valid;
        });
        double seconds = 0;
        {
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait(lock, [&] { return ready == workers; });
            const auto begin = Clock::now();
            start = true; cv.notify_all();
            cv.wait(lock, [&] { return done == workers; });
            seconds = std::chrono::duration<double>(Clock::now() - begin).count();
            verify = true; cv.notify_all();
        }
        for (auto& thread : threads) thread.join();
        double cpu = 0;
        long faults = 0;
        for (const auto& r : results) {
            if (!r.valid) throw std::runtime_error("sort corrupted exact hashes/provenance");
            cpu += r.cpu; faults += r.faults;
        }
        std::cout << std::fixed << std::setprecision(6) << "round=" << round
                  << " implementation=" << (candidate ? "after" : "before")
                  << " wall_seconds=" << seconds << " cpu_seconds=" << cpu
                  << " minor_faults=" << faults << " valid=1" << std::endl;
    }
}
