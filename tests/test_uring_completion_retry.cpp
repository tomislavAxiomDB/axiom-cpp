#include "uring_read.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool Available() { return UringRead::Tl().ok; }
    static bool Drained() {
        auto& owner = UringRead::Tl();
        return owner.ok && io_uring_sq_ready(&owner.ring) == 0 && io_uring_cq_ready(&owner.ring) == 0;
    }
};
}
namespace {
using namespace axiom;
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return predicate();
}
enum class Path { kPoint, kGroup, kPrefix };
struct Hook {
    Path path = Path::kPoint;
    std::atomic<bool> refuse{true};
    std::atomic<bool> accepted{false};
    std::atomic<bool> released{false};
    std::atomic<bool> early_exit{false};
    std::atomic<bool> submitted_suffix{false};
    std::atomic<bool> suffix_pending{false};
    std::atomic<unsigned> submissions{0};
    std::atomic<unsigned> refusals{0};
    std::atomic<unsigned> callbacks{0};
};
std::atomic<Hook*> active{nullptr};
class RefusingLogger final : public Logger {
public:
    RefusingLogger() : Logger(LogLevel::Info) {}
    std::atomic<unsigned> records{0};
    std::atomic<bool> inherited_close_context{false};
private:
    Status Write(LogLevel, std::string_view, std::string_view) override {
        if (current_io_retry_context != nullptr) inherited_close_context.store(true);
        ++records;
        return Status::IOError("fixture sink refusal");
    }
};
struct Pipe {
    int fd[2]{-1, -1};
    Pipe() { Require(::pipe2(fd, O_CLOEXEC) == 0, "pipe fixture"); }
    void Release() { if (fd[1] >= 0) { ::close(fd[1]); fd[1] = -1; } }
    ~Pipe() { Release(); if (fd[0] >= 0) ::close(fd[0]); }
};
struct File {
    int fd = -1;
    const std::array<unsigned char, 3> bytes{0x16, 0x71, 0xab};
    File() {
        char pattern[] = "/tmp/axiom-uring-completion-XXXXXX";
        fd = ::mkstemp(pattern);
        Require(fd >= 0, "file fixture");
        ::unlink(pattern);
        Require(::write(fd, bytes.data(), bytes.size()) == 3, "populate file fixture");
    }
    ~File() { if (fd >= 0) ::close(fd); }
};
}

extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __real_io_uring_submit_and_wait(io_uring*, unsigned) noexcept;
extern "C" int __real___io_uring_get_cqe(io_uring*, io_uring_cqe**, unsigned, unsigned, sigset_t*) noexcept;
extern "C" void __real_io_uring_queue_exit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* hook = active.load(std::memory_order_acquire);
    if (!hook) return __real_io_uring_submit(ring);
    const unsigned call = ++hook->submissions;
    if (hook->path == Path::kPrefix && call == 2) {
        hook->suffix_pending.store(true);
        return -EIO;
    }
    const unsigned tail = ring->sq.sqe_tail;
    const unsigned before = ring->sq.sqe_head;
    if (hook->path == Path::kPrefix && call == 1) ring->sq.sqe_tail = before + 1;
    const int submitted = __real_io_uring_submit(ring);
    ring->sq.sqe_tail = tail;
    if (submitted > 0 || ((ring->flags & IORING_SETUP_SQPOLL) && ring->sq.sqe_head != before))
        hook->accepted.store(true);
    return submitted;
}
extern "C" int __wrap_io_uring_submit_and_wait(io_uring* ring, unsigned count) noexcept {
    auto* hook = active.load(std::memory_order_acquire);
    if (hook && hook->suffix_pending.load()) hook->submitted_suffix.store(true);
    if (hook && hook->accepted.load() && hook->refuse.load()) {
        if (hook->path == Path::kGroup) { ++hook->refusals; return -EIO; }
    }
    return __real_io_uring_submit_and_wait(ring, count);
}
extern "C" int __wrap___io_uring_get_cqe(io_uring* ring, io_uring_cqe** cqe,
    unsigned submit, unsigned wait, sigset_t* mask) noexcept {
    auto* hook = active.load(std::memory_order_acquire);
    if (hook && hook->suffix_pending.load() && submit != 0) hook->submitted_suffix.store(true);
    if (hook && hook->accepted.load() && hook->refuse.load() && wait != 0 && hook->path != Path::kGroup) {
        if (submit != 0) hook->submitted_suffix.store(true);
        ++hook->refusals;
        *cqe = nullptr;
        return -EIO;
    }
    return __real___io_uring_get_cqe(ring, cqe, submit, wait, mask);
}
extern "C" void __wrap_io_uring_queue_exit(io_uring* ring) noexcept {
    if (auto* hook = active.load(std::memory_order_acquire)) {
        if (hook->accepted.load() && !hook->released.load()) hook->early_exit.store(true);
        hook->suffix_pending.store(false);
    }
    __real_io_uring_queue_exit(ring);
}

namespace {
bool Exercise(Path path) {
    Hook hook;
    hook.path = path;
    File file;
    Pipe pipe;
    auto sink = std::make_shared<RefusingLogger>();
    auto unrelated = std::make_shared<RefusingLogger>();
    std::atomic<uint64_t> failures{0};
    const DiagnosticContext diagnostics(sink.get(), &failures);
    IoRetryContext close;
    close.SetDiagnostics(DiagnosticContext(unrelated.get()));
    active.store(&hook);
    std::atomic<bool> done{false};
    bool unavailable = false, passed = false;
    std::string error;
    std::array<unsigned char, 3> bytes{};
    std::thread reader;
    struct Cleanup {
        Hook& hook; Pipe& pipe; std::thread& reader;
        ~Cleanup() {
            hook.refuse.store(false); hook.released.store(true); pipe.Release();
            if (reader.joinable()) reader.join();
        }
    } cleanup{hook, pipe, reader};
    reader = std::thread([&] {
        IoRetryScope inherited(&close);
        try {
            if (!UringReadTestPeer::Available()) unavailable = true;
            else {
                std::array<UringRead::Request, 2> requests{{
                    {pipe.fd[0], &bytes[0], 1, -1, -1}, {file.fd, &bytes[1], 1, 0, -1}}};
                if (path == Path::kPoint)
                    requests[0].result = UringRead::PreadNative(pipe.fd[0], &bytes[0], 1, -1, &diagnostics);
                else
                    UringRead::PreadBatchWithWork(requests.data(), requests.size(),
                        +[](void* opaque) noexcept { ++static_cast<Hook*>(opaque)->callbacks; }, &hook, &diagnostics);
                Require(requests[0].result == 1 && bytes[0] == 0x5e, "accepted read did not finish with its own bytes");
                Require(path == Path::kPoint || (requests[1].result == 1 && bytes[1] == file.bytes[0]),
                        "group or refused suffix changed bytes");
                Require(current_io_retry_context == &close && close.closing() && close.error() == 0,
                        "completion retry leaked scope or turned close intent into early I/O failure");
                Require(UringReadTestPeer::Drained(), "completion retry left a request queued");
                bytes.fill(0);
                UringRead::Request next{file.fd, bytes.data(), bytes.size(), 0, -1};
                UringRead::PreadBatch(&next, 1, &diagnostics);
                Require(next.result == 3 && bytes == file.bytes && UringReadTestPeer::Drained(),
                        "completion failure poisoned following same-thread batch/buffer reuse");
                passed = true;
            }
        } catch (const std::exception& exception) { error = exception.what(); }
        done.store(true, std::memory_order_release);
    });
    const bool reached = Until([&] { return done.load() || sink->records.load() >= 1; });
    if (!done.load()) {
        close.BeginClose();
        const bool retried_while_closing = Until([&] { return done.load() || sink->records.load() >= 2; });
        Require(retried_while_closing && !done.load() && close.error() == 0,
                "terminal close escaped before accepted completion drained");
        hook.refuse.store(false);
        // Restoring the transport alone still cannot complete the empty pipe.
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        Require(!done.load() && !hook.early_exit.load(), "read returned/reset before controlled completion");
    }
    hook.refuse.store(false);
    hook.released.store(true);
    const unsigned char payload = 0x5e;
    Require(::write(pipe.fd[1], &payload, 1) == 1, "release accepted read");
    pipe.Release();
    reader.join();
    active.store(nullptr);
    if (unavailable) return false;
    Require(reached && passed, error.empty() ? "completion fixture failed" : error.c_str());
    Require(hook.refusals.load() >= 1001 && !hook.early_exit.load() && !hook.submitted_suffix.load(),
            "persistent failure/owned prefix drain was not exercised");
    Require(hook.callbacks.load() == (path == Path::kPoint ? 0u : 1u), "overlap callback count changed");
    Require(sink->records.load() >= 2 && failures.load() == sink->records.load() &&
            !sink->inherited_close_context.load() && unrelated->records.load() == 0,
            "cold transport retry retained terminal context or lost explicit diagnostic ownership");
    std::cout << "PASS persistent completion refusal / close intent / "
              << (path == Path::kPoint ? "point" : path == Path::kGroup ? "group" : "accepted prefix") << '\n';
    return true;
}
}

int main(int argc, char** argv) {
    ::alarm(25);
    const bool sqpoll = argc == 2 && std::strcmp(argv[1], "--sqpoll") == 0;
    try {
        Require(argc == 1 || sqpoll, "unexpected fixture argument");
        // Direct-buffer correctness arms only; no database or benchmark config.
        Require(::setenv("AXIOM_SCAN_URING", "1", 1) == 0 &&
                ::setenv("AXIOM_URING_SQPOLL", sqpoll ? "1" : "0", 1) == 0 &&
                ::setenv("AXIOM_URING_IOPOLL", "0", 1) == 0 &&
                ::setenv("AXIOM_URING_SPIN_US", "0", 1) == 0, "select fixture ring mode");
        if (!Exercise(Path::kPoint)) return 77;
        Require(Exercise(Path::kGroup), "group ring unavailable");
        if (!sqpoll) Require(Exercise(Path::kPrefix), "prefix ring unavailable");
        return 0;
    } catch (const std::exception& error) {
        active.store(nullptr);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
