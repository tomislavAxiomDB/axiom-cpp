#include "uring_read.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool SubmittedWithoutCompletion() {
        auto& r = UringRead::Tl();
        return r.ok && r.batch_seq != 0 && io_uring_sq_ready(&r.ring) == 0 &&
               io_uring_cq_ready(&r.ring) == 0;
    }
    static bool Drained() {
        auto& r = UringRead::Tl();
        return r.ok && io_uring_sq_ready(&r.ring) == 0 && io_uring_cq_ready(&r.ring) == 0;
    }
};
}
namespace {
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Hook {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<unsigned> requested;
    size_t entered = 0;
    bool inject = false;
    std::atomic<unsigned> callbacks{0};
    bool submitted = false, producer_ok = true, producer_timed_out = false;
};
std::atomic<Hook*> active_hook{nullptr};
struct Pipes {
    std::vector<std::array<int, 2>> descriptors;
    explicit Pipes(size_t count) : descriptors(count, {-1, -1}) {
        for (auto& p : descriptors) Require(::pipe(p.data()) == 0, "pipe fixture failed");
    }
    ~Pipes() { for (auto& p : descriptors) for (int fd : p) if (fd >= 0) ::close(fd); }
};
}
extern "C" int __real_io_uring_submit_and_wait(io_uring*, unsigned) noexcept;
extern "C" int __wrap_io_uring_submit_and_wait(io_uring* ring, unsigned count) noexcept {
    if (auto* hook = active_hook.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(hook->mutex);
        hook->requested.push_back(count);
        const size_t call = hook->requested.size();
        if (hook->inject && call == 1) return -EINTR;
        if (hook->inject && call == 2) return -EAGAIN;
        ++hook->entered;
        hook->changed.notify_all();
    }
    return __real_io_uring_submit_and_wait(ring, count);
}
namespace {
void GroupWaitUsesSubmittedDemand(size_t count, bool inject) {
    Pipes pipes(count);
    std::vector<uint8_t> bytes(count);
    std::vector<axiom::UringRead::Request> requests(count);
    for (size_t i = 0; i < count; ++i)
        requests[i] = {pipes.descriptors[i][0], &bytes[i], 1, -1, -1};
    Hook hook;
    hook.inject = inject;
    active_hook.store(&hook, std::memory_order_release);
    // Each group stays incomplete until its count has reached the actual
    // kernel-wait API. Deliver bytes in reverse request order. A subsequent
    // group remains blocked separately, proving the threshold follows real
    // submitted demand rather than a fixed minimum or the total call size.
    std::thread producer([&] {
        size_t base = 0, group = 0;
        while (base < count) {
            bool entered;
            {
                std::unique_lock<std::mutex> lock(hook.mutex);
                entered = hook.changed.wait_for(lock, std::chrono::seconds(5),
                    [&] { return hook.entered > group; });
            }
            if (!entered) hook.producer_timed_out = true;
            const size_t end = entered ? base + std::min(axiom::UringRead::BatchWindow(), count - base) : count;
            hook.producer_ok &= hook.callbacks.load(std::memory_order_acquire) == 1;
            for (size_t i = end; i-- > base;) {
                const uint8_t value = static_cast<uint8_t>(i + 1);
                hook.producer_ok &= ::write(pipes.descriptors[i][1], &value, 1) == 1;
            }
            base = end;
            ++group;
        }
    });
    axiom::UringRead::PreadBatchWithWork(requests.data(), requests.size(),
        +[](void* opaque) noexcept {
            auto& hook = *static_cast<Hook*>(opaque);
            hook.submitted = axiom::UringReadTestPeer::SubmittedWithoutCompletion();
            hook.callbacks.fetch_add(1, std::memory_order_release);
        }, &hook);
    producer.join();
    active_hook.store(nullptr, std::memory_order_release);
    Require(hook.callbacks == 1 && hook.submitted && hook.producer_ok && !hook.producer_timed_out,
            "group wait did not follow actual submission and independent work");
    std::vector<unsigned> expected;
    const unsigned first = static_cast<unsigned>(std::min(count, axiom::UringRead::BatchWindow()));
    if (inject) { expected.push_back(first); expected.push_back(first); }
    for (size_t base = 0; base < count; base += axiom::UringRead::BatchWindow())
        expected.push_back(static_cast<unsigned>(std::min(count - base, axiom::UringRead::BatchWindow())));
    Require(hook.requested == expected, "kernel wait count did not follow each submitted group and retries");
    for (size_t i = 0; i < count; ++i)
        Require(requests[i].result == 1 && bytes[i] == static_cast<uint8_t>(i + 1),
                "out-of-order group bytes or completion tags were wrong");
    Require(axiom::UringReadTestPeer::Drained(), "group left an SQE or CQE for the next read");
}
void ShortErrorAndFollowingBatch() {
    const auto path = std::filesystem::temp_directory_path() /
        ("axiom-uring-group-" + std::to_string(::getpid()));
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    Require(fd >= 0, "open fixture failed");
    struct Cleanup {
        int fd; std::filesystem::path path;
        ~Cleanup() { ::close(fd); std::error_code error; std::filesystem::remove(path, error); }
    } cleanup{fd, path};
    const std::array<uint8_t, 2> source{17, 93};
    Require(::write(fd, source.data(), source.size()) == static_cast<ssize_t>(source.size()), "fixture write failed");
    std::array<uint8_t, 4> short_bytes{}, eof_bytes{}, invalid_bytes{};
    std::array<axiom::UringRead::Request, 3> requests{{
        {fd, short_bytes.data(), short_bytes.size(), 0, -1},
        {fd, eof_bytes.data(), eof_bytes.size(), static_cast<off_t>(source.size()), -1},
        {-1, invalid_bytes.data(), invalid_bytes.size(), 0, -1}}};
    axiom::UringRead::PreadBatch(requests.data(), requests.size());
    Require(requests[0].result == 2 && requests[1].result == 0 && requests[2].result == -1 &&
            short_bytes[0] == source[0] && short_bytes[1] == source[1],
            "short/EOF/error completion result was wrong");
    std::array<uint8_t, 2> following{};
    axiom::UringRead::Request next{fd, following.data(), following.size(), 0, -1};
    axiom::UringRead::PreadBatch(&next, 1);
    Require(next.result == static_cast<ssize_t>(following.size()) && following == source,
            "error batch poisoned a following read");
    if (axiom::UringRead::BatchEnabled())
        Require(axiom::UringReadTestPeer::Drained(), "error batch left completions queued");
}
}
int main() {
    try {
        if (axiom::UringRead::BatchEnabled()) {
            GroupWaitUsesSubmittedDemand(3, false);
            GroupWaitUsesSubmittedDemand(axiom::UringRead::BatchWindow() + 1, true);
        }
        ShortErrorAndFollowingBatch();
        std::cout << "uring group completion/demand/retry/error/drain passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
