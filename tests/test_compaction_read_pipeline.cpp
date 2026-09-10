#include "compaction_read_pipeline.h"
#include "io_account.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

template <class Predicate>
bool WaitUntil(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    do {
        if (predicate()) return true;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

struct Pipe {
    int descriptors[2]{-1, -1};
    ~Pipe() {
        if (descriptors[0] >= 0) ::close(descriptors[0]);
        CloseWriter();
    }
    void CloseWriter() {
        if (descriptors[1] >= 0) {
            ::close(descriptors[1]);
            descriptors[1] = -1;
        }
    }
};

bool CheckSchedulerSettled(const axiom::IoScheduler::Stats& before,
                           uint64_t requests) {
    const auto after = axiom::IoScheduler::Instance().GetStats();
    const size_t cls = static_cast<size_t>(axiom::IoAccount::kCompactRead);
    return after.classes[cls].grants == before.classes[cls].grants + requests &&
           after.classes[cls].inflight == before.classes[cls].inflight;
}

int CheckInterruptibleWake(int read_fd, void* first, void* second,
                          const uint8_t* expected) {
    Pipe pipe;
    if (::pipe2(pipe.descriptors, O_CLOEXEC) != 0) return 1;
    axiom::CompactionReadPipeline pipeline(2);
    if (!pipeline.available()) return 77;
    // This cleanup runs BEFORE pipeline destruction on every failure. Closing
    // the empty pipe wakes its blocked read; the worker can drain and join.
    struct ReleaseBeforeJoin {
        Pipe& pipe;
        ~ReleaseBeforeJoin() { pipe.CloseWriter(); }
    } release{pipe};

    const auto before = axiom::IoScheduler::Instance().GetStats();
    const auto delayed = pipeline.Submit(pipe.descriptors[0], first, 1, -1);
    if (delayed == 0) return 1;
    // The producer cannot accidentally enqueue both reads before the worker's
    // idle decision: observe that decision with the first read still blocked.
    if (!WaitUntil([&] {
            const auto stats = pipeline.GetStats();
            return stats.completed != 0 ||
                   (stats.kernel_inflight == 1 && stats.waiting_for_events);
        })) {
        std::cerr << "blocked pipe did not reach the read-worker idle wait\n";
        return 1;
    }
    if (pipeline.GetStats().completed != 0) {
        const ssize_t result = pipeline.Wait(delayed);
        if (result == -EINVAL || result == -EOPNOTSUPP || result == -ESPIPE) {
            std::cerr << "SKIP: host io_uring pipe reads unsupported: " << result << '\n';
            return 77;
        }
        std::cerr << "empty pipe read unexpectedly completed: " << result << '\n';
        return 1;
    }
    const auto independent = pipeline.Submit(read_fd, second, 4096, 4096);
    if (independent == 0 || !WaitUntil([&] {
            return pipeline.GetStats().completed == 1;
        })) {
        std::cerr << "new read waited behind an unrelated blocked pipe read\n";
        return 1;
    }
    // The pipe writer is STILL open and has supplied no data. Therefore this
    // completion proves that a new request woke the idle ring owner itself.
    if (pipeline.Wait(independent) != 4096 ||
        std::memcmp(second, expected + 4096, 4096) != 0 ||
        pipeline.Wait(independent) != -1) return 1;
    const auto blocked = pipeline.GetStats();
    if (blocked.active != 1 || blocked.kernel_inflight != 1 ||
        blocked.peak_kernel_inflight != 2 || blocked.completed != 1 ||
        blocked.submitted != 2) return 1;

    const uint8_t payload = 0xa7;
    ssize_t written;
    do { written = ::write(pipe.descriptors[1], &payload, sizeof(payload)); }
    while (written < 0 && errno == EINTR);
    if (written != 1 || pipeline.Wait(delayed) != 1 ||
        *static_cast<const uint8_t*>(first) != payload ||
        pipeline.Wait(delayed) != -1) return 1;
    const auto finished = pipeline.GetStats();
    if (finished.active != 0 || finished.kernel_inflight != 0 ||
        finished.completed != 2 || !CheckSchedulerSettled(before, 2)) return 1;

    // Exercise repeated empty-to-nonempty transitions and completion wakes,
    // keeping the same two buffers and the same two-request capacity.
    const auto cycle_before = axiom::IoScheduler::Instance().GetStats();
    for (unsigned cycle = 0; cycle < 32; ++cycle) {
        if (!WaitUntil([&] { return pipeline.GetStats().waiting_for_events; }))
            return 1;
        const auto a = pipeline.Submit(read_fd, first, 4096, 0);
        const auto b = pipeline.Submit(read_fd, second, 4096, 4096);
        if (a == 0 || b == 0 || pipeline.Wait(a) != 4096 ||
            pipeline.Wait(b) != 4096 ||
            std::memcmp(first, expected, 4096) != 0 ||
            std::memcmp(second, expected + 4096, 4096) != 0) return 1;
    }
    if (!CheckSchedulerSettled(cycle_before, 64)) return 1;
    std::cout << "blocked-first/new-read wake and 32 idle cycles passed\n";
    return 0;
}

int CheckShutdownDrain(void* buffer) {
    Pipe pipe;
    if (::pipe2(pipe.descriptors, O_CLOEXEC) != 0) return 1;
    auto pipeline = std::make_unique<axiom::CompactionReadPipeline>(2);
    if (!pipeline->available()) return 77;
    struct ReleaseBeforeJoin {
        Pipe& pipe;
        ~ReleaseBeforeJoin() { pipe.CloseWriter(); }
    } release{pipe};
    const auto before = axiom::IoScheduler::Instance().GetStats();
    if (pipeline->Submit(pipe.descriptors[0], buffer, 1, -1) == 0 ||
        !WaitUntil([&] {
            const auto stats = pipeline->GetStats();
            return stats.kernel_inflight == 1 && stats.waiting_for_events;
        })) return 1;

    // No Wait(token): destruction must harvest the still-owned request and
    // settle its scheduler grant before returning, without freeing its buffer.
    std::atomic<bool> destroy_started{false};
    std::thread destroy([owned = std::move(pipeline), &destroy_started]() mutable {
        destroy_started.store(true, std::memory_order_release);
        owned.reset();
    });
    const bool started = WaitUntil([&] {
        return destroy_started.load(std::memory_order_acquire);
    });
    const uint8_t payload = 0x39;
    ssize_t written;
    do { written = ::write(pipe.descriptors[1], &payload, sizeof(payload)); }
    while (written < 0 && errno == EINTR);
    pipe.CloseWriter();
    destroy.join();
    if (!started || written != 1 ||
        *static_cast<const uint8_t*>(buffer) != payload ||
        !CheckSchedulerSettled(before, 1)) return 1;
    std::cout << "outstanding-read shutdown/drain passed\n";
    return 0;
}

}  // namespace

int main() {
    // Last-resort bound for a broken transport/cleanup path; ordinary failure
    // closes the pipe and drains the worker rather than waiting for this alarm.
    ::alarm(30);
    char path[] = "/tmp/axiom-compaction-read-pipeline-XXXXXX";
    int write_fd = ::mkstemp(path);
    if (write_fd < 0) {
        std::cerr << "mkstemp failed: " << std::strerror(errno) << '\n';
        return 1;
    }
    struct FileCleanup {
        int fd = -1;
        const char* path = nullptr;
        ~FileCleanup() {
            if (fd >= 0) ::close(fd);
            if (path != nullptr) ::unlink(path);
        }
    } cleanup{write_fd, path};

    std::array<uint8_t, 8192> expected{};
    for (size_t i = 0; i < expected.size(); ++i)
        expected[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xffu);
    size_t written = 0;
    while (written != expected.size()) {
        const ssize_t n = ::write(write_fd, expected.data() + written,
                                  expected.size() - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            std::cerr << "temporary file write failed\n";
            return 1;
        }
        written += static_cast<size_t>(n);
    }
    if (::fdatasync(write_fd) != 0 || ::close(write_fd) != 0) {
        std::cerr << "temporary file sync/close failed\n";
        return 1;
    }
    cleanup.fd = -1;

    const int read_fd = ::open(path, O_RDONLY | O_DIRECT | O_CLOEXEC);
    if (read_fd < 0) {
        // Some CI temporary filesystems do not implement direct I/O. Production
        // requires it, but this host cannot exercise the transport invariant.
        return 77;
    }
    cleanup.fd = read_fd;

    void* first = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void* second = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (first == MAP_FAILED || second == MAP_FAILED) {
        std::cerr << "aligned read-buffer mmap failed\n";
        return 1;
    }
    struct BufferCleanup {
        void* first;
        void* second;
        ~BufferCleanup() {
            ::munmap(first, 4096);
            ::munmap(second, 4096);
        }
    } buffers{first, second};

    axiom::CompactionReadPipeline pipeline(/*max_inflight=*/1);
    if (!pipeline.available()) return 77;

    const auto before = axiom::IoScheduler::Instance().GetStats();
    const auto first_token = pipeline.Submit(read_fd, first, 4096, 0);
    const auto second_token = pipeline.Submit(read_fd, second, 4096, 4096);
    if (first_token == 0 || second_token == 0 || first_token == second_token) {
        std::cerr << "async submission did not produce distinct tokens\n";
        return 1;
    }
    if (pipeline.Wait(first_token) != 4096 ||
        pipeline.Wait(second_token) != 4096) {
        std::cerr << "async direct read returned a short/error completion\n";
        return 1;
    }
    if (std::memcmp(first, expected.data(), 4096) != 0 ||
        std::memcmp(second, expected.data() + 4096, 4096) != 0) {
        std::cerr << "async direct read data mismatch\n";
        return 1;
    }

    const auto stats = pipeline.GetStats();
    if (stats.capacity != 1 || stats.active != 0 ||
        stats.kernel_inflight != 0 || stats.peak_kernel_inflight != 1 ||
        stats.submitted != 2 || stats.completed != 2) {
        std::cerr << "pipeline bound/accounting mismatch: capacity="
                  << stats.capacity << " active=" << stats.active
                  << " kernel=" << stats.kernel_inflight
                  << " peak=" << stats.peak_kernel_inflight
                  << " submitted=" << stats.submitted
                  << " completed=" << stats.completed << '\n';
        return 1;
    }
    const auto after = axiom::IoScheduler::Instance().GetStats();
    const size_t cls = static_cast<size_t>(axiom::IoAccount::kCompactRead);
    if (after.classes[cls].grants != before.classes[cls].grants + 2 ||
        after.classes[cls].inflight != before.classes[cls].inflight) {
        std::cerr << "scheduler tickets did not settle at CQE completion\n";
        return 1;
    }

    const int wake = CheckInterruptibleWake(read_fd, first, second, expected.data());
    if (wake != 0) return wake;
    const int drain = CheckShutdownDrain(first);
    if (drain != 0) return drain;
    std::cout << "compaction async-read pipeline test passed\n";
    return 0;
}
