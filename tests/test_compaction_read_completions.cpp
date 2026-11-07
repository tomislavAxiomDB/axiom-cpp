#include "compaction_read_pipeline.h"
#include "io_account.h"
#include "io_retry.h"
#include "optional_compaction_io.h"
#include "record_page.h"
#include "sorted_run_reader.h"
#include "storage_io.h"

#include <liburing.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace axiom {
class CompactionReadPipelineTestPeer {
public:
    static void LastOperation(CompactionReadPipeline& pipeline) {
        pipeline.SetNextOperationForTesting(0, UINT64_MAX);
    }
};
}

namespace {
using namespace axiom;
void Require(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return predicate();
}
struct Pipe {
    int fd[2]{-1, -1};
    Pipe() { Require(::pipe2(fd, O_CLOEXEC) == 0, "create held read pipe"); }
    void Release() noexcept { if (fd[1] >= 0) { ::close(fd[1]); fd[1] = -1; } }
    void Send(const void* bytes, size_t length) {
        size_t done = 0;
        while (done < length) {
            const auto n = ::write(fd[1], static_cast<const char*>(bytes) + done, length - done);
            if (n < 0 && errno == EINTR) continue;
            Require(n > 0, "release genuine held data read"); done += static_cast<size_t>(n);
        }
    }
    void Send(unsigned char byte) { Send(&byte, 1); }
    ~Pipe() { Release(); if (fd[0] >= 0) ::close(fd[0]); }
};
struct Fault {
    int first_fd = -1, second_fd = -1;
    bool split = false, foreign = false, inject = true;
    ino_t reader_inode = 0;
    dev_t reader_device = 0;
    std::atomic<uint64_t> first_identity{0}, second_identity{0}, extra_identity{0};
    std::atomic<unsigned> mapped{0}, injected{0};
    std::atomic<int> real_extra_acceptance{0};
    std::atomic<bool> shape_error{false};
    std::atomic<pthread_t> worker{};
    std::atomic<bool> observe_join{false}, join_busy{false}, join_returned{false};
    std::atomic<int> join_probe{0};
};
std::atomic<Fault*> active{nullptr};
struct Observe {
    explicit Observe(Fault& value) { Require(!active.exchange(&value), "overlapping CQE fixture"); }
    ~Observe() { active = nullptr; }
};
IoScheduler::ClassStats Credits() {
    return IoScheduler::Instance().GetStats().classes[static_cast<size_t>(IoAccount::kCompactRead)];
}
void Settled(const IoScheduler::ClassStats& before, uint64_t count) {
    const auto after = Credits();
    Require(after.grants == before.grants + count && after.inflight == before.inflight &&
        after.inflight_units == before.inflight_units && after.queued == before.queued,
        "completion accounting leaked or released a credit twice");
}
}

extern "C" bool RealMapRead(int, off_t, size_t, axiom::storage::ReadExtent&)
    asm("__real__ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE");
extern "C" bool WrapMapRead(int, off_t, size_t, axiom::storage::ReadExtent&)
    asm("__wrap__ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE");
extern "C" bool WrapMapRead(int fd, off_t offset, size_t bytes, axiom::storage::ReadExtent& extent) {
    auto* fault = active.load(std::memory_order_acquire);
    if (fault && fault->split && fd == fault->first_fd && offset >= 0 && offset < 3) {
        ++fault->mapped;
        extent = {offset == 0 ? fault->first_fd : fault->second_fd, -1, std::min<size_t>(1, bytes), false};
        return true;
    }
    if (fault && fault->reader_inode && offset == 0 && bytes == 4096) {
        struct stat st{};
        if (::fstat(fd, &st) == 0 && st.st_ino == fault->reader_inode && st.st_dev == fault->reader_device) {
            ++fault->mapped;
            extent = {fault->second_fd, -1, bytes, false};
            return true;
        }
    }
    return RealMapRead(fd, offset, bytes, extent);
}

extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* fault = active.load(std::memory_order_acquire);
    if (!fault) return __real_io_uring_submit(ring);
    fault->worker.store(pthread_self(), std::memory_order_release);
    const unsigned prepared = ring->sq.sqe_tail - ring->sq.sqe_head;
    if (prepared != 1) {
        fault->shape_error = true;
        return __real_io_uring_submit(ring);
    }
    const auto& data = ring->sq.sqes[ring->sq.sqe_head & *ring->sq.kring_mask];
    if (data.opcode != IORING_OP_READ) {
        fault->shape_error = true;
        return __real_io_uring_submit(ring);
    }
    const auto identity = data.user_data;
    if (data.fd == fault->first_fd) fault->first_identity = identity;
    if (data.fd != fault->second_fd) return __real_io_uring_submit(ring);
    fault->second_identity = identity;
    if (!fault->inject) return __real_io_uring_submit(ring);
    auto* nop = io_uring_get_sqe(ring);
    if (!nop) {
        fault->shape_error = true;
        return __real_io_uring_submit(ring);
    }
    const uint64_t extra = fault->foreign ? UINT64_MAX : fault->first_identity.load();
    fault->extra_identity = extra;
    io_uring_prep_nop(nop);
    io_uring_sqe_set_data64(nop, extra);
    const int accepted = __real_io_uring_submit(ring);
    fault->real_extra_acceptance = accepted;
    ++fault->injected;
    // Exact prepared order: one tracked READ followed by one bufferless NOP.
    // Only the witnessed full two-SQE acceptance lets this test report the
    // tracked read's count. Any other return is preserved and fails the case;
    // this is not a normalization of accepted>prepared in production.
    return accepted == 2 ? 1 : accepted;
}

extern "C" int pthread_join(pthread_t thread, void** value) {
    using Join = int (*)(pthread_t, void**);
    static const auto real = reinterpret_cast<Join>(::dlsym(RTLD_NEXT, "pthread_join"));
    if (!real) return ESRCH;
    auto* fault = active.load(std::memory_order_acquire);
    if (!fault || !fault->observe_join.load(std::memory_order_acquire) ||
        !pthread_equal(thread, fault->worker.load(std::memory_order_acquire)))
        return real(thread, value);
    // Probe the exact pipeline worker at its actual destructor join boundary.
    // EBUSY proves it is still alive while the real read has no input. If it
    // already exited, tryjoin owns that join and the case must fail; never
    // call pthread_join a second time on a successfully joined thread.
    const int probe = pthread_tryjoin_np(thread, value);
    fault->join_probe = probe;
    if (probe != EBUSY) {
        fault->join_returned = true;
        return probe;
    }
    fault->join_busy.store(true, std::memory_order_release);
    const int result = real(thread, value);
    fault->join_returned.store(true, std::memory_order_release);
    return result;
}

namespace {
enum class Binding { kOwned, kLegacy, kNull };
void Continuation(Binding binding, bool foreign, bool destroy) {
    IoRetryContext owner, unrelated, waiter_owner;
    unrelated.SetAbortOnInvariantViolation(true);
    Pipe first, second, refused;
    std::array<unsigned char, 3> buffer{0xa5, 0xa5, 0xa5};
    unsigned char refused_byte = 0xd9;
    Fault fault; fault.first_fd = first.fd[0]; fault.second_fd = second.fd[0];
    fault.split = true; fault.foreign = foreign;
    Observe observe(fault);
    OptionalCompactionIo optional([] { return OptionalCompactionIo::Control{}; },
        OptionalCompactionIo::Scheduling::kReadyPriority);
    OptionalCompactionIo::Capacity optional_capacity(&optional, buffer.size());
    auto pipeline = std::make_unique<CompactionReadPipeline>(1);
    Require(pipeline->available(), "fixture requires actual io_uring pipe support");
    std::future<int> waiting, retrying;
    std::future<ssize_t> completing;
    std::thread destroying;
    std::atomic<bool> destroy_entered{false};
    struct Cleanup {
        Pipe& first; Pipe& second; Pipe& refused;
        IoRetryContext& owner;
        std::future<int>& waiting; std::future<int>& retrying;
        std::future<ssize_t>& completing;
        std::thread& destroying; std::unique_ptr<CompactionReadPipeline>& pipeline;
        ~Cleanup() {
            first.Release(); second.Release(); refused.Release(); owner.BeginClose();
            if (waiting.valid()) waiting.wait();
            if (retrying.valid()) retrying.wait();
            if (completing.valid()) completing.wait();
            if (destroying.joinable()) destroying.join();
            pipeline.reset();
        }
    } cleanup{first, second, refused, owner, waiting, retrying, completing, destroying, pipeline};
    const auto before = Credits();
    CompactionReadPipeline::Token token;
    {
        IoRetryScope ambient(&unrelated);
        if (binding == Binding::kLegacy) {
            // This owner is allowed to die immediately after legacy Submit.
            auto ephemeral = std::make_unique<IoRetryContext>();
            ephemeral->SetAbortOnInvariantViolation(true);
            token = pipeline->Submit(first.fd[0], buffer.data(), buffer.size(), 0, &optional, ephemeral.get());
        } else token = pipeline->SubmitOwned(first.fd[0], buffer.data(), buffer.size(), 0,
                                              binding == Binding::kOwned ? &owner : nullptr, &optional);
    }
    Require(token != 0 && Until([&] { return pipeline->GetStats().kernel_inflight == 1; }),
        "first physical extent did not become a held kernel borrower");
    waiting = std::async(std::launch::async, [&] {
        try { return pipeline->SubmitOwned(refused.fd[0], &refused_byte, 1, -1, &waiter_owner) == 0 ? 0 : 1; }
        catch (const IoShutdownError& error) { return error.code().value(); }
    });
    Require(Until([&] { return pipeline->GetStats().admission_waiters == 1; }), "capacity waiter was not retained");
    if (binding == Binding::kOwned) {
        retrying = std::async(std::launch::async, [&] {
            try { owner.Wait(EIO, std::chrono::seconds(30)); return 0; }
            catch (const IoShutdownError& error) { return error.code().value(); }
        });
        Require(Until([&] { return owner.retrying_requests() == 1; }), "sibling failed step was not retained");
    }
    first.Send(0x31);
    Require(Until([&] { return pipeline->GetStats().invalid_completions == 1; }), "extra kernel NOP CQE was not rejected");
    Require(!fault.shape_error && fault.injected == 1 && fault.real_extra_acceptance == 2 &&
        fault.mapped == 2 && fault.first_identity != 0 && fault.second_identity != 0 &&
        fault.first_identity != fault.second_identity && fault.extra_identity != fault.second_identity,
        "fixture missed exact continuation identities or real two-SQE acceptance");
    const auto held = pipeline->GetStats();
    // Optional I/O retains bytes for the whole logical read, including its
    // unissued suffix; the one-byte physical extent does not resize its permit.
    Require(held.completion_error == EILSEQ && held.active == 1 && held.kernel_inflight == 1 &&
        held.completed == 0 && held.submitted == 1 && optional.GetStats().inflight == buffer.size() &&
        buffer[0] == 0x31 && buffer[1] == 0xa5 && buffer[2] == 0xa5 && refused_byte == 0xd9,
        "extra CQE advanced bytes or released the genuine held borrower/credit");
    Require(waiting.wait_for(std::chrono::seconds(5)) == std::future_status::ready && waiting.get() == EILSEQ &&
        waiter_owner.error() == EILSEQ, "integrity failure did not wake/refuse admission");
    Require(unrelated.error() == 0 && !unrelated.closing() &&
        owner.error() == (binding == Binding::kOwned ? EILSEQ : 0), "completion adopted an unbound/expired owner");
    if (retrying.valid()) Require(retrying.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
        retrying.get() == EILSEQ, "initiating owner was not latched before sibling join");
    if (destroy) {
        fault.observe_join.store(true, std::memory_order_release);
        destroying = std::thread([&] { destroy_entered = true; pipeline.reset(); });
        Require(Until([&] { return destroy_entered.load(); }), "destructor did not start");
        Require(Until([&] { return fault.join_busy.load() || fault.join_returned.load(); }) &&
            fault.join_busy && fault.join_probe == EBUSY && !fault.join_returned && buffer[1] == 0xa5,
            "destructor failed to join the still-live genuine read owner before release");
        second.Send(0x32);
        destroying.join();
        Require(fault.join_returned, "genuine completion failed to finish the observed worker join");
    } else {
        completing = std::async(std::launch::async, [&] { return pipeline->Wait(token); });
        Require(Until([&] { return pipeline->GetStats().completion_waiters == 1; }) &&
            pipeline->GetStats().kernel_inflight == 1 && buffer[1] == 0xa5,
            "Wait did not remain parked on the genuine held physical completion");
        second.Send(0x32);
        Require(completing.get() == -EILSEQ && pipeline->Wait(token) == -1,
            "genuine final CQE failed to release its own failed logical token");
        const auto drained = pipeline->GetStats();
        Require(drained.active == 0 && drained.kernel_inflight == 0 && drained.completed == 1,
            "integrity drain accounting mismatch");
    }
    Require(buffer == std::array<unsigned char, 3>{0x31, 0x32, 0xa5} &&
        fault.mapped == 2 && fault.injected == 1 && optional.GetStats().inflight == 0,
        "held kernel buffer was not retained through final CQE/destruction");
    Settled(before, 1);
    std::cout << "PASS real " << (foreign ? "foreign" : "retired continuation")
        << " NOP CQE, held authentic read, owner binding and " << (destroy ? "destruction" : "Wait") << '\n';
}

void HealthyContinuation() {
    IoRetryContext owner;
    Pipe first, second;
    std::array<unsigned char, 2> bytes{0xa5, 0xa5};
    Fault fault; fault.first_fd = first.fd[0]; fault.second_fd = second.fd[0];
    fault.split = true; fault.inject = false;
    Observe observe(fault);
    CompactionReadPipeline pipeline(1);
    Require(pipeline.available(), "healthy continuation requires io_uring");
    struct Release { Pipe& a; Pipe& b; ~Release() { a.Release(); b.Release(); } } release{first, second};
    const auto before = Credits();
    const auto token = pipeline.SubmitOwned(first.fd[0], bytes.data(), bytes.size(), 0, &owner);
    first.Send(0x51); second.Send(0x52);
    Require(token && pipeline.Wait(token) == 2 && bytes == std::array<unsigned char, 2>{0x51, 0x52} &&
        fault.mapped == 2 && fault.first_identity != fault.second_identity && !owner.error() &&
        pipeline.GetStats().completed == 1 && pipeline.GetStats().kernel_inflight == 0,
        "healthy physical continuation changed logical result, identities or ownership");
    Settled(before, 1);
    std::cout << "PASS healthy physical extents retain one logical token and scheduler grant\n";
}

void CompletedToken() {
    IoRetryContext completed_owner, active_owner;
    Pipe first, second;
    unsigned char one = 0xa5, two = 0xa5;
    Fault fault; fault.first_fd = first.fd[0]; fault.second_fd = second.fd[0];
    Observe observe(fault);
    CompactionReadPipeline pipeline(1);
    Require(pipeline.available(), "completed-token fixture requires io_uring");
    struct Release { Pipe& a; Pipe& b; ~Release() { a.Release(); b.Release(); } } release{first, second};
    const auto before = Credits();
    const auto old = pipeline.SubmitOwned(first.fd[0], &one, 1, -1, &completed_owner);
    first.Send(0x61);
    Require(old && Until([&] { return pipeline.GetStats().completed == 1; }), "first token did not complete");
    const auto live = pipeline.SubmitOwned(second.fd[0], &two, 1, -1, &active_owner);
    Require(live && live != old && Until([&] { return pipeline.GetStats().invalid_completions == 1; }),
        "slot-reuse duplicate was not observed");
    Require(fault.real_extra_acceptance == 2 && !fault.shape_error && completed_owner.error() == 0 &&
        active_owner.error() == EILSEQ && pipeline.GetStats().completed == 1 &&
        pipeline.GetStats().kernel_inflight == 1 && two == 0xa5,
        "duplicate completed token aliased reused slot or latched a completed owner");
    Require(pipeline.Wait(old) == 1 && one == 0x61, "completed token's original result was changed");
    second.Send(0x62);
    Require(pipeline.Wait(live) == -EILSEQ && two == 0x62, "reused slot did not drain its genuine CQE");
    Settled(before, 2);
    std::cout << "PASS completed-but-unwaited token and physical slot generation isolation\n";
}

void Exhaustion() {
    IoRetryContext owner;
    Pipe first, last;
    unsigned char before_byte = 0xa5, final_byte = 0xa5, refused = 0xd9;
    Fault fault; fault.first_fd = first.fd[0]; fault.second_fd = last.fd[0]; fault.inject = false;
    Observe observe(fault);
    CompactionReadPipeline pipeline(1);
    Require(pipeline.available(), "operation exhaustion requires io_uring");
    struct Release { Pipe& a; Pipe& b; ~Release() { a.Release(); b.Release(); } } release{first, last};
    const auto before = Credits();
    const auto initial = pipeline.SubmitOwned(first.fd[0], &before_byte, 1, -1, &owner);
    first.Send(0x41); Require(initial && pipeline.Wait(initial) == 1, "initial operation failed");
    CompactionReadPipelineTestPeer::LastOperation(pipeline);
    const auto final = pipeline.SubmitOwned(last.fd[0], &final_byte, 1, -1, &owner);
    Require(final && Until([&] { return pipeline.GetStats().kernel_inflight == 1; }) &&
        fault.first_identity != fault.second_identity && fault.second_identity == UINT64_MAX &&
        pipeline.GetStats().admission_error == EOVERFLOW && !pipeline.available(),
        "last physical identity was reused, skipped, or failed to refuse admission");
    Require(pipeline.SubmitOwned(last.fd[0], &refused, 1, -1, &owner) == 0 &&
        !owner.error() && final_byte == 0xa5 && refused == 0xd9 &&
        pipeline.GetStats().completion_error == 0 && pipeline.GetStats().kernel_inflight == 1,
        "physical exhaustion cancelled a genuine read or terminalized ordinary fallback");
    last.Send(0x42);
    Require(pipeline.Wait(final) == 1 && final_byte == 0x42 && pipeline.GetStats().active == 0,
        "MAX operation lost its own completion");
    Settled(before, 2);
    std::cout << "PASS physical operation identity MAX/0 refusal without ABA or lost ownership\n";
}

void ReaderBoundary(const std::filesystem::path& file) {
    std::array<unsigned char, 4096> page{};
    WriteRecordPageHeader(page.data(), 2, false);
    EncodedRecordHeader header;
    Require(header.Encode(1, 0, 1, 1, 0, RecordType::kPut), "reader fixture header");
    size_t offset = 2;
    for (size_t i = 0; i < header.key_length_bytes; ++i) page[offset++] = header.key_length[i];
    page[offset++] = 'k';
    for (size_t i = 0; i < header.metadata_bytes; ++i) page[offset++] = header.metadata[i];
    page[offset] = 'v';
    const int fd = ::open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    Require(fd >= 0, "reader fixture open");
    struct stat st{};
    const auto wrote = ::write(fd, page.data(), page.size());
    const int stat_result = ::fstat(fd, &st); ::close(fd);
    Require(wrote == static_cast<ssize_t>(page.size()) && stat_result == 0, "reader fixture write/stat");
    Pipe pipe;
    Fault fault; fault.second_fd = pipe.fd[0]; fault.foreign = true;
    fault.reader_inode = st.st_ino; fault.reader_device = st.st_dev;
    Observe observe(fault);
    CompactionReadPipeline pipeline(1);
    Require(pipeline.available(), "reader completion fixture requires io_uring");
    SortedRunReader reader;
    std::future<bool> reading;
    struct Cleanup {
        Pipe& pipe; std::future<bool>& reading; SortedRunReader& reader;
        ~Cleanup() { pipe.Release(); if (reading.valid()) reading.wait(); reader.Close(); }
    } cleanup{pipe, reading, reader};
    Require(reader.Open({file.string()}, "", false, 0, true, &pipeline, 4096,
        nullptr, 1, 0, 0, 1, 0), "reader open");
    {
        // Legacy Open promises no retained owner. A temporary ambient scope
        // may expire before both the extra CQE and the genuine read complete.
        IoRetryContext ephemeral; ephemeral.SetAbortOnInvariantViolation(true);
        IoRetryScope scope(&ephemeral); reader.PrimePrefetch();
    }
    Require(Until([&] { return pipeline.GetStats().invalid_completions == 1; }) &&
        fault.real_extra_acceptance == 2 && !fault.shape_error && pipeline.GetStats().kernel_inflight == 1,
        "reader missed actual foreign CQE with live borrowed buffer");
    reading = std::async(std::launch::async, [&] {
        std::vector<uint8_t> key, value;
        return reader.Next(key, value);
    });
    pipe.Send(page.data(), page.size());
    Require(!reading.get() && reader.Status().value() == EILSEQ &&
        pipeline.GetStats().kernel_inflight == 0 && pipeline.GetStats().completed == 1,
        "reader replaced integrity-failed prefetch with successful synchronous data");
    reader.Close();
    std::cout << "PASS reader drains genuine completion then exposes corruption before sync fallback\n";
}
}

int main() {
    ::alarm(75);
    char pattern[] = "/tmp/axiom-read-completion-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 2;
    try {
        HealthyContinuation();
        Continuation(Binding::kOwned, false, false);
        Continuation(Binding::kOwned, true, true);
        Continuation(Binding::kLegacy, false, false);
        Continuation(Binding::kNull, true, false);
        CompletedToken(); Exhaustion(); ReaderBoundary(std::filesystem::path(directory) / "source.sst");
        std::filesystem::remove_all(directory);
        std::cout << "PASS per-SQE identity, genuine completion drain and explicit asynchronous owner lifetime\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n';
        return 1;
    }
}
