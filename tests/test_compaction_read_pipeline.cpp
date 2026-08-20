#include "compaction_read_pipeline.h"
#include "io_account.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

int main() {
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

    std::cout << "compaction async-read pipeline test passed\n";
    return 0;
}
