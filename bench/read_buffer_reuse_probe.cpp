// Bounded causal probe, not an end-to-end benchmark. Uses only its own unlinked
// /var/tmp rootfs file, never a database store. Link against existing axiom_core.
// Usage: read_buffer_reuse_probe [both|discard|reuse] [reads_per_producer=64]
//                              [start_delay_ms=0]
#include "compaction_read_pipeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <signal.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern "C" __attribute__((noinline)) void ReadBufferProbePhase(unsigned mode) {
    asm volatile("" : : "r"(mode) : "memory");
}

namespace {
constexpr size_t kProducers = 8;
constexpr size_t kBuffers = 2;
constexpr size_t kReadBytes = 1u << 20;
constexpr size_t kFileBytes = kProducers * kReadBytes;
constexpr size_t kPressureBytes = 8u << 20;
constexpr uint8_t kPattern = 0x5a;
using Clock = std::chrono::steady_clock;

uint64_t Ns(Clock::duration duration) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}
uint64_t CpuNs() {
    timespec now{};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now) != 0)
        throw std::runtime_error("process CPU clock failed");
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ull +
           static_cast<uint64_t>(now.tv_nsec);
}
rusage Usage() {
    rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0)
        throw std::runtime_error("getrusage failed");
    return usage;
}

struct Buffer {
    Buffer() {
        void* mapping = ::mmap(nullptr, kReadBytes, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping == MAP_FAILED) throw std::runtime_error("read buffer mmap failed");
        data = static_cast<uint8_t*>(mapping);
    }
    ~Buffer() { if (data != nullptr) (void)::munmap(data, kReadBytes); }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    uint8_t* data = nullptr;
};

struct File {
    File() {
        char path[] = "/var/tmp/axiom-read-reuse-probe.XXXXXX";
        fd = ::mkstemp(path);
        if (fd < 0) throw std::runtime_error("/var/tmp mkstemp failed");
        // This exact, freshly created inode is disposable. Unlink immediately
        // so even the watchdog's process exit leaves no retained test file.
        if (::unlink(path) != 0) {
            ::close(fd);
            fd = -1;
            throw std::runtime_error("disposable file unlink failed");
        }
        try {
            Buffer seed;
            std::memset(seed.data, kPattern, kReadBytes);
            size_t written = 0;
            while (written < kFileBytes) {
                const ssize_t result = ::pwrite(fd, seed.data, kReadBytes,
                                                static_cast<off_t>(written));
                if (result < 0 && errno == EINTR) continue;
                if (result != static_cast<ssize_t>(kReadBytes))
                    throw std::runtime_error("disposable file write failed");
                written += static_cast<size_t>(result);
            }
            if (::fdatasync(fd) != 0) throw std::runtime_error("file sync failed");
            (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
            const int flags = ::fcntl(fd, F_GETFL);
            if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_DIRECT) != 0)
                throw std::runtime_error("rootfs file does not support O_DIRECT");
        } catch (...) {
            ::close(fd);
            fd = -1;
            throw;
        }
    }
    ~File() { if (fd >= 0) ::close(fd); }
    int fd = -1;
};

struct alignas(64) Counters {
    uint64_t reads = 0;
    uint64_t errors = 0;
    uint64_t submit_ns = 0;
    uint64_t submit_max_ns = 0;
    uint64_t request_ns = 0;
    uint64_t request_max_ns = 0;
};

// Join every user of the pipeline/buffers before either owner can destruct,
// including a partial thread-start failure. The hard deadline exits the whole
// isolated process rather than unmapping an in-flight direct-I/O target.
struct Workers {
    ~Workers() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            start = true;
        }
        stop.store(true, std::memory_order_release);
        changed.notify_all();
        for (auto& worker : producers) if (worker.joinable()) worker.join();
        if (pressure.joinable()) pressure.join();
    }
    void AwaitStart() {
        std::unique_lock<std::mutex> lock(mutex);
        ++ready;
        changed.notify_all();
        changed.wait(lock, [&] { return start; });
    }
    std::mutex mutex;
    std::condition_variable changed;
    size_t ready = 0;
    bool start = false;
    std::atomic<bool> stop{false};
    std::vector<std::thread> producers;
    std::thread pressure;
};

bool RunPhase(int fd, bool reuse, size_t read_count) {
    const auto prepare_begin = Clock::now();
    const uint64_t prepare_cpu = CpuNs();
    const auto prepare_usage = Usage();
    std::array<std::array<Buffer, kBuffers>, kProducers> buffers;
    if (reuse) {
        for (auto& producer : buffers) {
            for (auto& buffer : producer) {
                volatile uint8_t* resident = buffer.data;
                for (size_t page = 0; page < kReadBytes; page += 4096)
                    resident[page] = 0;
            }
        }
    }
    const uint64_t prepare_wall_ns = Ns(Clock::now() - prepare_begin);
    const uint64_t prepare_cpu_ns = CpuNs() - prepare_cpu;
    const auto prepared_usage = Usage();
    axiom::CompactionReadPipeline pipeline(kProducers);
    if (!pipeline.available()) throw std::runtime_error("io_uring unavailable");
    std::array<Counters, kProducers> counters{};
    std::atomic<uint64_t> pressure_cycles{0};
    std::atomic<uint64_t> pressure_errors{0};
    Workers workers;
    workers.producers.reserve(kProducers);
    workers.pressure = std::thread([&] {
        (void)::pthread_setname_np(::pthread_self(), "reuse-vma");
        workers.AwaitStart();
        while (!workers.stop.load(std::memory_order_acquire)) {
            void* mapping = ::mmap(nullptr, kPressureBytes, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapping == MAP_FAILED) {
                pressure_errors.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            std::memset(mapping, 0x3c, kPressureBytes);
            if (::munmap(mapping, kPressureBytes) != 0) {
                pressure_errors.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            pressure_cycles.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::yield();
        }
    });
    for (size_t producer = 0; producer < kProducers; ++producer) {
        workers.producers.emplace_back([&, producer] {
            (void)::pthread_setname_np(::pthread_self(), "reuse-producer");
            workers.AwaitStart();
            if (workers.stop.load(std::memory_order_acquire)) return;
            auto& out = counters[producer];
            const off_t offset = static_cast<off_t>(producer * kReadBytes);
            auto submit = [&](size_t slot) {
                const auto start = Clock::now();
                const auto token = pipeline.Submit(
                    fd, buffers[producer][slot].data, kReadBytes, offset);
                const uint64_t elapsed = Ns(Clock::now() - start);
                out.submit_ns += elapsed;
                out.submit_max_ns = std::max(out.submit_max_ns, elapsed);
                return std::make_pair(token, start);
            };
            try {
                auto current = submit(0);
                for (size_t request = 0; request < read_count; ++request) {
                    const size_t slot = request % kBuffers;
                    const ssize_t bytes = current.first == 0 ? -1 :
                        pipeline.Wait(current.first);
                    const uint64_t elapsed = Ns(Clock::now() - current.second);
                    out.request_ns += elapsed;
                    out.request_max_ns = std::max(out.request_max_ns, elapsed);
                    // One current plus one prefetch target, and at most one
                    // outstanding token per producer, just like a cursor.
                    if (request + 1 < read_count) current = submit((slot + 1) % kBuffers);
                    if (bytes != static_cast<ssize_t>(kReadBytes)) ++out.errors;
                    else {
                        const uint8_t* data = buffers[producer][slot].data;
                        bool valid = data[kReadBytes - 1] == kPattern;
                        for (size_t page = 0; page < kReadBytes; page += 4096)
                            valid = valid && data[page] == kPattern;
                        if (!valid) ++out.errors;
                    }
                    ++out.reads;
                    if (!reuse && ::madvise(buffers[producer][slot].data,
                                            kReadBytes, MADV_DONTNEED) != 0)
                        ++out.errors;
                }
            } catch (...) { ++out.errors; }
        });
    }
    {
        std::unique_lock<std::mutex> lock(workers.mutex);
        workers.changed.wait(lock, [&] { return workers.ready == kProducers + 1; });
    }
    const auto usage_begin = Usage();
    const uint64_t cpu_begin = CpuNs();
    const auto begin = Clock::now();
    ReadBufferProbePhase(reuse ? 1u : 0u);
    ::alarm(10);
    {
        std::lock_guard<std::mutex> lock(workers.mutex);
        workers.start = true;
    }
    workers.changed.notify_all();
    for (auto& worker : workers.producers) worker.join();
    workers.stop.store(true, std::memory_order_release);
    workers.pressure.join();
    const uint64_t elapsed_ns = Ns(Clock::now() - begin);
    const uint64_t cpu_ns = CpuNs() - cpu_begin;
    const auto usage_end = Usage();
    ::alarm(0);
    Counters sum;
    for (const auto& out : counters) {
        sum.reads += out.reads;
        sum.errors += out.errors;
        sum.submit_ns += out.submit_ns;
        sum.request_ns += out.request_ns;
        sum.submit_max_ns = std::max(sum.submit_max_ns, out.submit_max_ns);
        sum.request_max_ns = std::max(sum.request_max_ns, out.request_max_ns);
    }
    sum.errors += pressure_errors.load(std::memory_order_relaxed);
    const auto stats = pipeline.GetStats();
    const bool valid = sum.errors == 0 && sum.reads == kProducers * read_count &&
        stats.active == 0 && stats.kernel_inflight == 0 &&
        stats.submitted == sum.reads && stats.completed == sum.reads;
    std::printf("mode=%s pid=%d producers=%zu buffers_per_producer=%zu "
                "buffer_bytes=%zu queue_capacity=%zu read_count=%llu read_bytes=%llu "
                "elapsed_ns=%llu cpu_ns=%llu prepare_wall_ns=%llu prepare_cpu_ns=%llu "
                "prepare_minor_faults=%ld prepare_major_faults=%ld "
                "minor_faults=%ld major_faults=%ld pressure_bytes=%zu pressure_cycles=%llu "
                "submit_mean_ns=%llu submit_max_ns=%llu request_mean_ns=%llu "
                "request_max_ns=%llu errors=%llu active=%zu kernel_inflight=%zu "
                "peak_kernel_inflight=%zu valid=%d\n",
                reuse ? "reuse" : "discard", ::getpid(), kProducers, kBuffers,
                kReadBytes, stats.capacity,
                static_cast<unsigned long long>(sum.reads),
                static_cast<unsigned long long>(sum.reads * kReadBytes),
                static_cast<unsigned long long>(elapsed_ns),
                static_cast<unsigned long long>(cpu_ns),
                static_cast<unsigned long long>(prepare_wall_ns),
                static_cast<unsigned long long>(prepare_cpu_ns),
                prepared_usage.ru_minflt - prepare_usage.ru_minflt,
                prepared_usage.ru_majflt - prepare_usage.ru_majflt,
                usage_end.ru_minflt - usage_begin.ru_minflt,
                usage_end.ru_majflt - usage_begin.ru_majflt, kPressureBytes,
                static_cast<unsigned long long>(pressure_cycles.load()),
                static_cast<unsigned long long>(sum.reads ? sum.submit_ns / sum.reads : 0),
                static_cast<unsigned long long>(sum.submit_max_ns),
                static_cast<unsigned long long>(sum.reads ? sum.request_ns / sum.reads : 0),
                static_cast<unsigned long long>(sum.request_max_ns),
                static_cast<unsigned long long>(sum.errors), stats.active,
                stats.kernel_inflight, stats.peak_kernel_inflight, valid);
    std::fflush(stdout);
    return valid;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "both";
        const size_t reads = argc > 2 ? std::stoul(argv[2]) : 64;
        const unsigned delay_ms = argc > 3 ? std::stoul(argv[3]) : 0;
        if (argc > 4 || (mode != "both" && mode != "discard" && mode != "reuse") ||
            reads == 0 || reads > 1024 || delay_ms > 3000)
            throw std::invalid_argument("usage: probe [both|discard|reuse] [reads 1..1024] [delay-ms 0..3000]");
        if (::setenv("AXIOM_IO_SCHED_MODE", "off", 1) != 0)
            throw std::runtime_error("cannot disable unrelated scheduler adaptation");
        struct sigaction action{};
        action.sa_handler = [](int) {
            constexpr char message[] = "read-buffer probe exceeded 10-second phase deadline\n";
            const ssize_t ignored = ::write(STDERR_FILENO, message, sizeof(message) - 1);
            (void)ignored;
            ::_exit(124);
        };
        ::sigemptyset(&action.sa_mask);
        if (::sigaction(SIGALRM, &action, nullptr) != 0)
            throw std::runtime_error("cannot install phase watchdog");
        File file;
        std::printf("probe_ready pid=%d mode=%s file=/var/tmp/unlinked-owned-inode "
                    "file_bytes=%zu fixed_reads_per_producer=%zu phase_deadline_seconds=10\n",
                    ::getpid(), mode.c_str(), kFileBytes, reads);
        std::fflush(stdout);
        if (delay_ms != 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        bool valid = true;
        if (mode == "both" || mode == "discard") valid = RunPhase(file.fd, false, reads);
        if (valid && (mode == "both" || mode == "reuse")) valid = RunPhase(file.fd, true, reads);
        return valid ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "read-buffer probe failed: %s\n", error.what());
        return 1;
    }
}
