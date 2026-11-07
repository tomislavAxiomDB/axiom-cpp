#include "uring_read.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool Available() { return UringRead::Tl().ok; }
    static bool Drained() {
        auto& owner = UringRead::Tl();
        return !owner.ok || (io_uring_sq_ready(&owner.ring) == 0 &&
                             io_uring_cq_ready(&owner.ring) == 0);
    }
    static void SetSequence(uint64_t sequence) { UringRead::Tl().batch_seq = sequence; }
    static uint64_t Sequence() { return UringRead::Tl().batch_seq; }
};
}

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct File {
    int fd = -1;
    const std::array<unsigned char, 3> bytes{0x19, 0x57, 0xa3};
    File() {
        char path[] = "/tmp/axiom-uring-partial-XXXXXX";
        fd = ::mkstemp(path);
        Require(fd >= 0, "cannot create ordinary-file fixture");
        ::unlink(path);
        Require(::write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()),
                "cannot populate ordinary-file fixture");
    }
    ~File() { if (fd >= 0) ::close(fd); }
};
struct Pipe {
    int ends[2]{-1, -1};
    Pipe() { Require(::pipe2(ends, O_CLOEXEC) == 0, "cannot create blocked-read fixture"); }
    ~Pipe() { for (int fd : ends) if (fd >= 0) ::close(fd); }
    void CloseWriter() { if (ends[1] >= 0) { ::close(ends[1]); ends[1] = -1; } }
};
struct Hook {
    size_t prefix = 1;
    int refusal = -EIO;
    bool sqpoll = false;
    bool point = false;
    bool fail_reinit = false;
    bool permission_completion = false;
    std::atomic<unsigned> submit_calls{0};
    std::atomic<unsigned> callbacks{0};
    std::atomic<unsigned> actual_prefix{0};
    std::atomic<bool> rejecting{true};
    std::atomic<bool> released{false};
    std::atomic<bool> reset_seen{false};
    std::atomic<bool> premature_reset{false};
    std::atomic<bool> submitted_suffix{false};
    std::atomic<bool> permission_injected{false};
    std::atomic<bool> done{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool unavailable = false;
    bool passed = false;
    std::string error;
};
std::atomic<Hook*> active_hook{nullptr};
void Entered(Hook& hook) {
    { std::lock_guard<std::mutex> lock(hook.mutex); hook.entered = true; }
    hook.changed.notify_all();
}
void Overlap(void* argument) noexcept {
    auto& hook = *static_cast<Hook*>(argument);
    hook.callbacks.fetch_add(1, std::memory_order_relaxed);
    if (hook.permission_completion) errno = EDOM;
    Entered(hook);
}
}

extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __real_io_uring_submit_and_wait(io_uring*, unsigned) noexcept;
extern "C" int __real_io_uring_queue_init(unsigned, io_uring*, unsigned) noexcept;
extern "C" void __real_io_uring_queue_exit(io_uring*) noexcept;

extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* hook = active_hook.load(std::memory_order_acquire);
    if (!hook || !hook->rejecting.load()) return __real_io_uring_submit(ring);
    const unsigned call = hook->submit_calls.fetch_add(1);
    if (call != 0 || hook->prefix == 0) return hook->refusal;
    if (hook->sqpoll) {
        // Publish a real full group to the SQ thread, then expose the wake
        // refusal result. Published entries may already be accepted despite
        // that error; the pipe request proves their buffers stay borrowed.
        const unsigned before = ring->sq.sqe_head;
        (void)__real_io_uring_submit(ring);
        hook->actual_prefix.store(ring->sq.sqe_head - before);
        hook->rejecting.store(false);
        if (hook->point) Entered(*hook);
        return hook->refusal;
    }
    // Keep the suffix prepared in liburing while submitting a real prefix.
    // Restoring sqe_tail leaves that suffix eligible for a subsequent submit,
    // which this wrapper refuses. No accepted operation is mocked.
    const unsigned tail = ring->sq.sqe_tail;
    ring->sq.sqe_tail = ring->sq.sqe_head + static_cast<unsigned>(hook->prefix);
    const int accepted = __real_io_uring_submit(ring);
    ring->sq.sqe_tail = tail;
    if (accepted > 0) hook->actual_prefix.store(static_cast<unsigned>(accepted));
    if (accepted == 2 && hook->permission_completion) {
        // The invalid-fd request completes while the accepted pipe read stays
        // blocked. Fault only its completed CQE status to -EPERM before the
        // caller can harvest it. This preserves real kernel ownership/timing
        // and keeps the overlap callback independent of the calling ring.
        io_uring_cqe* completion = nullptr;
        if (io_uring_wait_cqe(ring, &completion) == 0 && completion &&
            (io_uring_cqe_get_data64(completion) & 0xffffffffu) == 1 &&
            completion->res == -EBADF) {
            completion->res = -EPERM;
            hook->permission_injected.store(true);
        }
    }
    return accepted;
}
extern "C" int __wrap_io_uring_submit_and_wait(io_uring* ring, unsigned count) noexcept {
    auto* hook = active_hook.load(std::memory_order_acquire);
    if (hook && !hook->sqpoll && hook->rejecting.load() && hook->actual_prefix.load() != 0)
        hook->submitted_suffix.store(true);
    return __real_io_uring_submit_and_wait(ring, count);
}
extern "C" int __wrap_io_uring_queue_init(unsigned count, io_uring* ring, unsigned flags) noexcept {
    auto* hook = active_hook.load(std::memory_order_acquire);
    if (hook && hook->fail_reinit && hook->reset_seen.load()) {
        errno = ERANGE;  // Cleanup must not overwrite the saved CQE error.
        return -EIO;
    }
    return __real_io_uring_queue_init(count, ring, flags);
}
extern "C" void __wrap_io_uring_queue_exit(io_uring* ring) noexcept {
    if (auto* hook = active_hook.load(std::memory_order_acquire)) {
        if (hook->actual_prefix.load() != 0 && !hook->released.load())
            hook->premature_reset.store(true);
        hook->reset_seen.store(true);
        hook->rejecting.store(false);
    }
    __real_io_uring_queue_exit(ring);
}

namespace {
bool Exercise(const char* name, size_t prefix, int refusal, bool fail_reinit,
              bool permission_completion, bool sqpoll, bool point = false) {
    File file;
    Pipe pipe;
    Hook hook;
    hook.prefix = prefix;
    hook.refusal = refusal;
    hook.fail_reinit = fail_reinit;
    hook.permission_completion = permission_completion;
    hook.sqpoll = sqpoll;
    hook.point = point;
    active_hook.store(&hook, std::memory_order_release);
    std::thread reader([&] {
        try {
            if (!axiom::UringReadTestPeer::Available()) {
                hook.unavailable = true;
                Entered(hook);
            } else {
                std::array<unsigned char, 3> bytes{};
                std::array<axiom::UringRead::Request, 3> requests{{
                    {pipe.ends[0], &bytes[0], 1, -1, -1},
                    {prefix == 2 ? -1 : file.fd, &bytes[1], 1, 0, -1},
                    {file.fd, &bytes[2], 1, 1, -1}}};
                if (point) requests[0].result = axiom::UringRead::PreadNative(pipe.ends[0], &bytes[0], 1, -1);
                else axiom::UringRead::PreadBatchWithWork(requests.data(), requests.size(), Overlap, &hook);
                const int result_errno = errno;
                Require(requests[0].result == 1 && bytes[0] == 0xc7,
                        "accepted read was discarded, reread, or returned incorrect bytes");
                if (!point) {
                    Require(requests[2].result == 1 && bytes[2] == file.bytes[1], "suffix result changed");
                    if (prefix == 2) Require(requests[1].result == -1, "accepted error result was lost");
                    else Require(requests[1].result == 1 && bytes[1] == file.bytes[0], "second read changed");
                }
                if (permission_completion)
                    Require(hook.permission_injected.load() && result_errno == EPERM,
                            "kernel -EPERM was not normalized before fallback return");
                Require(axiom::UringReadTestPeer::Drained(), "read left an owned SQE or CQE");
                // Reuse the same calling thread and buffers after the failure.
                // A failed ring reinit must also leave this fallback correct.
                bytes.fill(0);
                axiom::UringRead::Request following{file.fd, bytes.data(), bytes.size(), 0, -1};
                axiom::UringRead::PreadBatch(&following, 1);
                Require(following.result == 3 && bytes == file.bytes,
                        "partial submission poisoned the next batch/buffer reuse");
                Require(axiom::UringReadTestPeer::Drained(), "next batch left queued completions");
                hook.passed = true;
            }
        } catch (const std::exception& error) { hook.error = error.what(); }
        hook.done.store(true, std::memory_order_release);
        hook.changed.notify_all();
    });

    bool entered, returned_early;
    {
        std::unique_lock<std::mutex> lock(hook.mutex);
        entered = hook.changed.wait_for(lock, std::chrono::seconds(3), [&] {
            return hook.entered || hook.done.load(std::memory_order_acquire);
        });
        // This is a deliberately blocked real read. A call/reset which finishes
        // before the controlled release has abandoned a still-borrowed buffer.
        returned_early = hook.changed.wait_for(lock, std::chrono::milliseconds(40), [&] {
            return hook.done.load(std::memory_order_acquire) || hook.premature_reset.load();
        });
    }
    hook.released.store(true);
    const unsigned char payload = 0xc7;
    const ssize_t written = ::write(pipe.ends[1], &payload, 1);
    pipe.CloseWriter();  // Every failure path lets the real read finish before join.
    reader.join();
    active_hook.store(nullptr, std::memory_order_release);
    if (hook.unavailable) return false;
    Require(entered && !returned_early && !hook.premature_reset.load(),
            "returned/reset before the accepted read completed");
    Require(written == 1 && hook.passed, hook.error.empty() ? "reader fixture failed" : hook.error.c_str());
    Require(hook.actual_prefix.load() == prefix, "fixture did not accept the requested real prefix");
    Require(!hook.submitted_suffix.load(), "prefix drain submitted the refused suffix");
    Require(hook.callbacks.load() == (point ? 0u : 1u), "overlap callback did not execute exactly once");
    std::cout << "PASS " << name << '\n';
    return true;
}

void ZeroAccepted() {
    File file;
    Hook hook;
    hook.prefix = 0;
    hook.released.store(true);
    active_hook.store(&hook, std::memory_order_release);
    std::array<unsigned char, 3> bytes{};
    axiom::UringRead::Request request{file.fd, bytes.data(), bytes.size(), 0, -1};
    axiom::UringRead::PreadBatchWithWork(&request, 1, Overlap, &hook);
    active_hook.store(nullptr, std::memory_order_release);
    Require(request.result == 3 && bytes == file.bytes && hook.actual_prefix.load() == 0 &&
            hook.reset_seen.load() && hook.callbacks.load() == 1 && axiom::UringReadTestPeer::Drained(),
            "zero-accepted refusal did not fall back cleanly");
    std::cout << "PASS zero accepted fallback\n";
}

void SequenceRollover() {
    File file;
    Require(axiom::UringReadTestPeer::Available() && axiom::UringReadTestPeer::Drained(),
            "rollover fixture requires a real idle ring");
    axiom::UringReadTestPeer::SetSequence(UINT32_MAX - uint64_t{1});
    std::array<unsigned char, 3> bytes{};
    axiom::UringRead::Request request{file.fd, bytes.data(), bytes.size(), 0, -1};
    axiom::UringRead::PreadBatch(&request, 1);
    Require(request.result == 3 && bytes == file.bytes &&
            axiom::UringReadTestPeer::Sequence() == UINT32_MAX && axiom::UringReadTestPeer::Drained(),
            "batch before generation rollover failed");
    bytes.fill(0);
    Require(axiom::UringRead::PreadNative(file.fd, bytes.data(), bytes.size(), 0) == 3 &&
            bytes == file.bytes && axiom::UringReadTestPeer::Sequence() == 0 &&
            axiom::UringReadTestPeer::Drained(), "point read at generation rollover failed");
    bytes.fill(0);
    axiom::UringRead::PreadBatch(&request, 1);
    Require(request.result == 3 && bytes == file.bytes &&
            axiom::UringReadTestPeer::Sequence() == 1 && axiom::UringReadTestPeer::Drained(),
            "batch after generation rollover failed");
    axiom::UringReadTestPeer::SetSequence(UINT32_MAX);
    bytes.fill(0);
    axiom::UringRead::PreadBatch(&request, 1);
    Require(request.result == 3 && bytes == file.bytes &&
            axiom::UringReadTestPeer::Sequence() == 0 && axiom::UringReadTestPeer::Drained(),
            "batch at generation rollover failed");
    Require(axiom::UringRead::PreadNative(file.fd, bytes.data(), bytes.size(), 0) == 3 &&
            bytes == file.bytes && axiom::UringReadTestPeer::Sequence() == 1 &&
            axiom::UringReadTestPeer::Drained(), "point read after batch rollover failed");
    std::cout << "PASS same-thread batch/point generation rollover\n";
}
}

int main(int argc, char** argv) {
    ::alarm(25);
    const bool sqpoll = argc == 2 && std::strcmp(argv[1], "--sqpoll") == 0;
    try {
        Require(argc == 1 || sqpoll, "unexpected fixture argument");
        // Fixture-only transport arms. Engine/benchmark configuration is never
        // loaded or modified by this direct-buffer ownership regression.
        Require(::setenv("AXIOM_SCAN_URING", "1", 1) == 0 &&
                ::setenv("AXIOM_URING_SQPOLL", sqpoll ? "1" : "0", 1) == 0 &&
                ::setenv("AXIOM_URING_IOPOLL", "0", 1) == 0, "cannot select fixture ring mode");
        if (sqpoll) {
            if (!Exercise("SQPOLL published group / rejected wake", 3, -EIO, false, false, true)) return 77;
            if (!Exercise("SQPOLL published point / rejected wake", 1, -EIO, false, false, true, true)) return 77;
        } else {
            if (!Exercise("accepted prefix / permanent refusal", 1, -EIO, false, false, false)) return 77;
            Require(Exercise("accepted prefix / exhausted EAGAIN", 1, -EAGAIN, false, false, false), "ring unavailable");
            Require(Exercise("accepted prefix / repeated zero submit", 1, 0, false, false, false), "ring unavailable");
            Require(Exercise("out-of-order error / failed reinit / EPERM", 2, -EIO, true, true, false), "ring unavailable");
            ZeroAccepted();
        }
        SequenceRollover();
        return 0;
    } catch (const std::exception& error) {
        active_hook.store(nullptr, std::memory_order_release);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
