#include "uring_read.h"

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool SubmittedWithoutCompletion() {
        auto& ring = UringRead::Tl();
        return ring.ok && ring.batch_seq != 0 &&
            io_uring_sq_ready(&ring.ring) == 0 && io_uring_cq_ready(&ring.ring) == 0;
    }
};
}
namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Pipes {
    std::vector<std::array<int, 2>> descriptors;
    explicit Pipes(size_t count) : descriptors(count, {-1, -1}) {
        for (auto& pair : descriptors) Require(::pipe(pair.data()) == 0, "pipe failed");
    }
    ~Pipes() { for (const auto& pair : descriptors) for (int fd : pair) if (fd >= 0) ::close(fd); }
};
void SubmittedReadOverlapsWork(size_t count) {
    Pipes pipes(count);
    std::vector<uint8_t> bytes(count, 0);
    std::vector<axiom::UringRead::Request> requests(count);
    for (size_t i = 0; i < count; ++i)
        requests[i] = {pipes.descriptors[i][0], &bytes[i], 1, -1, -1};
    struct Work { Pipes* pipes; size_t calls = 0; bool submitted = false, writes_ok = true; } work{&pipes};
    // Reads remain pending until independent work writes the pipe bytes. If
    // completion is awaited before work, the test times out. SQ/CQ state also
    // proves real submission occurred before work, not merely SQE preparation.
    axiom::UringRead::PreadBatchWithWork(requests.data(), requests.size(),
        [](void* opaque) noexcept {
            auto& work = *static_cast<Work*>(opaque);
            ++work.calls;
            work.submitted = axiom::UringReadTestPeer::SubmittedWithoutCompletion();
            for (size_t i = 0; i < work.pipes->descriptors.size(); ++i) {
                const uint8_t value = static_cast<uint8_t>(i + 1);
                work.writes_ok &= ::write(work.pipes->descriptors[i][1], &value, 1) == 1;
            }
        }, &work);
    Require(work.calls == 1 && work.submitted && work.writes_ok,
            "work did not execute once after actual submission");
    for (size_t i = 0; i < count; ++i)
        Require(requests[i].result == 1 && bytes[i] == static_cast<uint8_t>(i + 1),
                "overlapped read returned wrong bytes or left a completion");
}
void FileAndEmptyBatches() {
    const auto path = std::filesystem::temp_directory_path() /
        ("axiom-uring-overlap-" + std::to_string(::getpid()));
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    Require(fd >= 0, "open fixture failed");
    struct Cleanup { int fd; std::filesystem::path path;
        ~Cleanup() { ::close(fd); std::error_code error; std::filesystem::remove(path, error); }
    } cleanup{fd, path};
    std::array<uint8_t, 4096> source{}, result{};
    for (size_t i = 0; i < source.size(); ++i) source[i] = static_cast<uint8_t>(i * 17);
    Require(::write(fd, source.data(), source.size()) == static_cast<ssize_t>(source.size()), "write fixture failed");
    size_t calls = 0;
    const auto work = +[](void* opaque) noexcept { ++*static_cast<size_t*>(opaque); };
    axiom::UringRead::Request read{fd, result.data(), result.size(), 0, -1};
    axiom::UringRead::PreadBatchWithWork(&read, 1, work, &calls);
    Require(calls == 1 && read.result == static_cast<ssize_t>(result.size()) && source == result,
            "file/fallback read or callback failed");
    axiom::UringRead::PreadBatchWithWork(nullptr, 0, work, &calls);
    Require(calls == 2, "empty batch did not execute work exactly once");
    result.fill(0);
    axiom::UringRead::PreadBatch(&read, 1);
    Require(read.result == static_cast<ssize_t>(result.size()) && source == result,
            "ordinary batch after overlapped batch was poisoned");
}
}
int main() {
    try {
        if (axiom::UringRead::BatchEnabled()) {
            SubmittedReadOverlapsWork(1);
            SubmittedReadOverlapsWork(axiom::UringRead::BatchWindow() + 7);
        }
        FileAndEmptyBatches();
        std::cout << "uring overlap/drain/fallback passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
