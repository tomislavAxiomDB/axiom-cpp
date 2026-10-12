#include "async_page_writer.h"

#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <fcntl.h>
#include <unistd.h>

namespace {
using Writer = axiom::AsyncPageWriter;
constexpr size_t kPage = 4096;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct File {
    explicit File(const char* path, int flags) : fd(::open(path, flags, 0600)) {
        Require(fd >= 0, "open failed");
    }
    ~File() { if (fd >= 0) ::close(fd); }
    int fd;
};

void CheckClose(Writer::WriteMode mode, const std::filesystem::path& path) {
    // All capacities and deadlines below belong only to this bounded fixture.
    // /dev/full supplies an actual persistent ENOSPC without filling a disk.
    axiom::IoRetryContext failing, independent;
    File refused("/dev/full", O_WRONLY | O_CLOEXEC);
    File output(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC);
    axiom::OptionalCompactionIo optional([] { return 1.0; });
    {
        Writer bad(kPage, 4, axiom::IoAccount::kCompactWrite,
                   Writer::RecyclePolicy::kReuseUntilDrain, mode, &optional, &failing);
        Writer good(kPage, 4, axiom::IoAccount::kFlushWrite,
                    Writer::RecyclePolicy::kReuseUntilDrain, mode, nullptr, &independent);
        struct CloseGuard {
            axiom::IoRetryContext& owner;
            ~CloseGuard() { owner.BeginClose(); }
        } terminal_guard{failing};
        uint8_t* held = bad.Acquire();
        std::memset(held, 0x63, kPage);
        auto* first = bad.Acquire();
        auto* second = bad.Acquire();
        std::memset(first, 0x42, kPage);
        std::memset(second, 0x51, kPage);
        if (mode == Writer::WriteMode::kSequential) {
            bad.Submit(refused.fd, first, kPage);
            bad.Submit(refused.fd, second, kPage);
        } else {
            bad.SubmitAt(refused.fd, first, kPage, 0);
            bad.SubmitAt(refused.fd, second, kPage, kPage);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (failing.retrying_requests() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        if (failing.retrying_requests() == 0) {
            failing.BeginClose();
            Require(false, "failed writer never entered its retry");
        }

        // The failed writer retains its sole submitted bytes and the producer's
        // held buffer. A second owner reaches I/O and drain while that retry is
        // still held; no process-global cancellation or worker stop is allowed.
        Require(first[0] == 0x42 && held[0] == 0x63, "retry discarded source bytes");
        auto healthy = std::async(std::launch::async, [&] {
            auto* buffer = good.Acquire();
            std::memset(buffer, 0x79, kPage);
            if (mode == Writer::WriteMode::kSequential) good.Submit(output.fd, buffer, kPage);
            else good.SubmitAt(output.fd, buffer, kPage, 0);
            return good.Drain();
        });
        const bool healthy_ready = healthy.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        failing.BeginClose();  // Always release the failed owner before assertions unwind.
        Require(healthy_ready && healthy.get() == 0, "unrelated writer could not complete");
        Require(bad.Drain() == ENOSPC && bad.Drain() == ENOSPC,
                "terminal drain hid or changed its storage error");
        Require(failing.error() == ENOSPC && independent.error() == 0,
                "terminal error crossed database ownership");
        Require(held[0] == 0x63, "drain discarded a producer-owned buffer");
        Require(optional.GetStats().inflight == 0, "cancelled writes retained I/O permits");
        bool refused_new_work = false;
        try { (void)bad.Acquire(); }
        catch (const axiom::IoShutdownError& error) { refused_new_work = error.code().value() == ENOSPC; }
        Require(refused_new_work, "failed writer admitted fresh production");
        std::array<uint8_t, kPage> bytes{};
        Require(::pread(output.fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()),
                "independent output was not readable");
        for (uint8_t byte : bytes) Require(byte == 0x79, "independent output changed");
    }
    Require(optional.GetStats().inflight == 0 && optional.GetStats().capacity == 0,
            "writer teardown retained I/O ownership");
    Require(failing.retrying_requests() == 0, "retry outlived its owner");
}
}  // namespace

int main() {
    char pattern[] = "/tmp/axiom-io-retry-close.XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 1;
    try {
        axiom::IoRetryContext stopped;
        stopped.BeginClose();
        stopped.RequestCompactionStop();
        bool healthy_stop = false, real_error = false;
        try { stopped.ThrowIfCompactionStopped(); }
        catch (const axiom::CompactionStopped&) { healthy_stop = true; }
        Require(healthy_stop && stopped.error() == 0, "healthy stop manufactured an I/O error");
        stopped.RecordCloseError(ENOSPC);
        try { stopped.ThrowIfCompactionStopped(); }
        catch (const axiom::IoShutdownError& error) { real_error = error.code().value() == ENOSPC; }
        Require(real_error, "healthy stop masked a real storage error");
        CheckClose(Writer::WriteMode::kSequential, std::filesystem::path(directory) / "sequential");
        CheckClose(Writer::WriteMode::kDisjointOffsets, std::filesystem::path(directory) / "positional");
        std::filesystem::remove_all(directory);
        std::cout << "terminal retry/drain and independent-owner isolation PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(directory);
        return 1;
    }
}
