#include "compaction_read_pipeline.h"
#include "io_account.h"
#include "io_retry.h"
#include "optional_compaction_io.h"
#include "record_page.h"
#include "sorted_run_reader.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace axiom {
class CompactionReadPipelineTestPeer {
public:
    static void Next(CompactionReadPipeline& pipeline, uint64_t token) {
        pipeline.SetNextTokenForTesting(token);
    }
};
}  // namespace axiom

namespace {
using namespace axiom;
using Token = CompactionReadPipeline::Token;
constexpr Token kLast = std::numeric_limits<Token>::max();
thread_local bool fail_next_allocation = false;
thread_local bool allocation_failed = false;
void Require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < end)
        std::this_thread::yield();
    return predicate();
}
struct Pipe {
    int fd[2]{-1, -1};
    Pipe() { Require(::pipe2(fd, O_CLOEXEC) == 0, "pipe fixture"); }
    void CloseWriter() noexcept {
        if (fd[1] >= 0) { ::close(fd[1]); fd[1] = -1; }
    }
    void Send(unsigned char value) {
        ssize_t n;
        do { n = ::write(fd[1], &value, 1); } while (n < 0 && errno == EINTR);
        Require(n == 1, "release held pipe read");
    }
    ~Pipe() { CloseWriter(); if (fd[0] >= 0) ::close(fd[0]); }
};
auto Credits() {
    return IoScheduler::Instance().GetStats().classes[static_cast<size_t>(IoAccount::kCompactRead)];
}
void Settled(const IoScheduler::ClassStats& before, uint64_t grants) {
    const auto after = Credits();
    Require(after.grants == before.grants + grants && after.inflight == before.inflight &&
            after.inflight_units == before.inflight_units && after.queued == before.queued,
            "scheduler credit leaked or settled twice");
}

void Exhaustion(bool shutdown_last) {
    OptionalCompactionIo optional([] { return OptionalCompactionIo::Control{}; },
        OptionalCompactionIo::Scheduling::kReadyPriority);
    OptionalCompactionIo::Capacity capacity(&optional, 6);
    std::array<Pipe, 6> pipes;
    std::array<unsigned char, 6> buffers{};
    buffers.fill(0xa5);
    auto pipeline = std::make_unique<CompactionReadPipeline>(3);
    Require(pipeline->available(), "fixture requires working io_uring");
    std::array<std::thread, 6> callers;
    std::array<std::atomic<Token>, 6> tokens{};
    std::array<std::atomic<bool>, 6> done{};
    std::array<std::exception_ptr, 6> failures;
    std::thread destroying;
    std::atomic<bool> destroy_entered{false};
    for (size_t i = 0; i < 6; ++i) { tokens[i].store(0); done[i].store(false); }
    struct Cleanup {
        std::array<Pipe, 6>& pipes;
        std::array<std::thread, 6>& callers;
        std::thread& destroying;
        ~Cleanup() {
            // Release every borrowed buffer before waiting for any Submit or
            // pipeline destructor, including assertion/launch failures.
            for (auto& pipe : pipes) pipe.CloseWriter();
            for (auto& caller : callers) if (caller.joinable()) caller.join();
            if (destroying.joinable()) destroying.join();
        }
    } cleanup{pipes, callers, destroying};
    const auto before = Credits();
    const auto start = [&](size_t index) {
        callers[index] = std::thread([&, index] {
            try {
                tokens[index].store(pipeline->Submit(pipes[index].fd[0],
                    &buffers[index], 1, -1, &optional), std::memory_order_release);
            } catch (...) { failures[index] = std::current_exception(); }
            done[index].store(true, std::memory_order_release);
        });
    };
    // Reserve in a known order without assuming all three scheduler grants
    // can coexist. Submit's active count precedes its scheduler wait.
    for (size_t i = 0; i < 3; ++i) {
        start(i);
        Require(Until([&] { return pipeline->GetStats().active == i + 1; }),
                "initial request did not reserve its own buffer");
    }
    CompactionReadPipelineTestPeer::Next(*pipeline, kLast - 1);
    start(3); start(4);
    Require(Until([&] { return pipeline->GetStats().admission_waiters == 2; }),
            "two producers did not reach the capacity wait");
    pipes[0].Send(0x30);
    Require(Until([&] {
        const auto s = pipeline->GetStats();
        return s.completed == 1 && s.active == 3 && s.admission_waiters == 1;
    }), "MAX-1 request did not refill the released capacity");
    start(5);
    Require(Until([&] { return pipeline->GetStats().admission_waiters == 2; }),
            "second boundary waiter did not reach capacity wait");
    pipes[1].Send(0x31);
    Require(Until([&] {
        const auto s = pipeline->GetStats();
        return s.admission_error == EOVERFLOW && s.admission_waiters == 0;
    }), "last token failed to wake capacity waiters before held reads completed");
    Require(Until([&] {
        for (size_t i = 3; i < 6; ++i)
            if (done[i].load(std::memory_order_acquire) && tokens[i].load() == 0) return true;
        return false;
    }), "exhausted capacity waiter did not return refusal");
    size_t refused = 6;
    for (size_t i = 3; i < 6; ++i)
        if (done[i].load(std::memory_order_acquire) && tokens[i].load() == 0) {
            Require(refused == 6 && !failures[i], "multiple or exceptional boundary refusals");
            refused = i;
        }
    const auto held = pipeline->GetStats();
    Require(refused != 6 && !pipeline->available() && held.active == 3 && held.completed == 2 &&
            held.transport_error == 0 && optional.GetStats().inflight == 3,
            "admission exhaustion cancelled accepted requests or retained refused credit");
    unsigned char extra = 0xd9;
    Require(pipeline->Submit(pipes[2].fd[0], &extra, 1, -1, &optional) == 0 && extra == 0xd9 &&
            optional.GetStats().inflight == 3,
            "permanent refusal accepted another buffer or scheduler grant");
    for (size_t i = 2; i < 6; ++i)
        Require(buffers[i] == 0xa5, "held/refused buffer changed before its own read completed");

    // Let the final two tokens finish while the original token3 remains live.
    // Completed-but-unwaited token1/token2 also stay in the request map.
    for (size_t i = 3; i < 6; ++i) if (i != refused) pipes[i].Send(0x30 + i);
    Require(Until([&] {
        for (const auto& value : done) if (!value.load(std::memory_order_acquire)) return false;
        return true;
    }), "scheduler admission did not finish while independent reads completed");
    for (auto& caller : callers) caller.join();
    for (const auto& failure : failures) if (failure) std::rethrow_exception(failure);
    Require(tokens[0] == 1 && tokens[1] == 2 && tokens[2] == 3,
            "old request identities changed");
    std::set<Token> identities;
    for (size_t i = 0; i < 6; ++i) if (tokens[i] != 0) identities.insert(tokens[i]);
    Require(identities == std::set<Token>{1, 2, 3, kLast - 1, kLast},
            "MAX-1/MAX boundary wrapped, reused, or skipped a valid token");
    for (size_t i = 0; i < 6; ++i) if (i != 2 && i != refused) {
        Require(pipeline->Wait(tokens[i]) == 1 && buffers[i] == 0x30 + i &&
                pipeline->Wait(tokens[i]) == -1, "Wait consumed another request's buffer or token");
    }
    Require(Until([&] { return pipeline->GetStats().kernel_inflight == 1; }),
            "old token did not remain a real held kernel read");
    Require(pipeline->GetStats().active == 1 && buffers[2] == 0xa5 &&
            optional.GetStats().inflight == 1, "old live request was retired by exhaustion");
    if (shutdown_last) {
        // Retain ownership in this scope if std::thread construction fails;
        // Cleanup can release the pipe before the pipeline destructor runs.
        destroying = std::thread([&] {
            destroy_entered.store(true, std::memory_order_release);
            pipeline.reset();
        });
        Require(Until([&] { return destroy_entered.load(std::memory_order_acquire); }),
                "pipeline destructor did not start");
        pipes[2].Send(0x32);
        destroying.join();
    } else {
        pipes[2].Send(0x32);
        Require(pipeline->Wait(tokens[2]) == 1 && pipeline->Wait(tokens[2]) == -1,
                "old live token lost its own completion");
        const auto final = pipeline->GetStats();
        Require(final.active == 0 && final.kernel_inflight == 0 && final.submitted == 5 &&
                final.completed == 5 && final.admission_error == EOVERFLOW && final.transport_error == 0,
                "final exhaustion accounting mismatch");
    }
    Require(buffers[2] == 0x32 && buffers[refused] == 0xa5 && optional.GetStats().inflight == 0,
            "shutdown/Wait failed to retain the accepted buffer or touched the refused buffer");
    Settled(before, 5);
    std::cout << "PASS MAX-1/MAX/0, waiting admission and held old token "
              << (shutdown_last ? "shutdown drain" : "Wait drain") << '\n';
}

void WritePage(const std::filesystem::path& path) {
    std::array<uint8_t, 4096> page{};
    WriteRecordPageHeader(page.data(), 2, false);
    EncodedRecordHeader header;
    Require(header.Encode(1, 0, 1, 1, 0, RecordType::kPut), "encode reader fixture");
    size_t offset = 2;
    for (size_t i = 0; i < header.key_length_bytes; ++i) page[offset++] = header.key_length[i];
    page[offset++] = 'k';
    for (size_t i = 0; i < header.metadata_bytes; ++i) page[offset++] = header.metadata[i];
    page[offset] = 'v';
    const int fd = ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    Require(fd >= 0, "open reader fixture");
    const auto written = ::write(fd, page.data(), page.size());
    const int synced = ::fdatasync(fd);
    ::close(fd);
    Require(written == static_cast<ssize_t>(page.size()) && synced == 0, "write reader fixture");
}
void OpenReader(SortedRunReader& reader, const std::filesystem::path& file,
                CompactionReadPipeline& pipeline) {
    Require(reader.Open({file.string()}, "", false, 0, true, &pipeline, 4096,
                        nullptr, 1, 0, 0, 1, 0), "open real reader");
}
void Model(SortedRunReader& reader) {
    std::vector<uint8_t> key, value;
    Require(reader.Next(key, value) && key == std::vector<uint8_t>{'k'} &&
            value == std::vector<uint8_t>{'v'}, "reader changed model");
    Require(!reader.Next(key, value) && !reader.Status(), "reader did not reach clean EOF");
}
void ReaderFallbackAndException(const std::filesystem::path& file) {
    IoRetryContext owner;
    IoRetryScope scope(&owner);
    {
        CompactionReadPipeline pipeline(1);
        Require(pipeline.available(), "reader pipeline unavailable");
        CompactionReadPipelineTestPeer::Next(pipeline, kLast);
        SortedRunReader reader;
        OpenReader(reader, file, pipeline);
        reader.PrimePrefetch();
        Require(!pipeline.available() && pipeline.GetStats().admission_error == EOVERFLOW,
                "reader did not consume the last valid token");
        Model(reader); reader.Close();
        const auto before = pipeline.GetStats();
        OpenReader(reader, file, pipeline);
        reader.PrimePrefetch();
        Model(reader); reader.Close();
        const auto after = pipeline.GetStats();
        Require(after.submitted == before.submitted && after.completed == before.completed &&
                after.active == 0 && after.kernel_inflight == 0 && owner.error() == 0,
                "exhausted reader fallback accepted async work or terminalized its owner");
    }
    {
        CompactionReadPipeline pipeline(1);
        Require(pipeline.available(), "exception pipeline unavailable");
        SortedRunReader reader;
        OpenReader(reader, file, pipeline);
        allocation_failed = false;
        fail_next_allocation = true;
        bool refused = false;
        try { reader.PrimePrefetch(); }
        catch (const std::bad_alloc&) { refused = true; }
        fail_next_allocation = false;
        Require(refused && allocation_failed && pipeline.GetStats().active == 0 &&
                pipeline.GetStats().submitted == 0, "real pre-admission allocation did not fail cleanly");
        reader.PrimePrefetch();
        Require(pipeline.GetStats().submitted == 1,
                "failed Submit left the reader's in-flight prefetch flag set");
        Model(reader); reader.Close();
        Require(pipeline.GetStats().active == 0 && owner.error() == 0,
                "retrying reader leaked the failed request or changed allocation policy");
    }
    std::cout << "PASS exhausted reader synchronous fallback and throwing Submit cursor cleanup\n";
}

void Collision(bool explicit_owner) {
    IoRetryContext owner, foreign;
    foreign.SetAbortOnInvariantViolation(true);
    IoRetryScope unrelated(&foreign);
    Pipe pipe;
    unsigned char accepted = 0xa5, refused = 0xd9;
    OptionalCompactionIo optional([] { return OptionalCompactionIo::Control{}; },
        OptionalCompactionIo::Scheduling::kReadyPriority);
    OptionalCompactionIo::Capacity capacity(&optional, 2);
    CompactionReadPipeline pipeline(2);
    Require(pipeline.available(), "collision pipeline unavailable");
    struct Release {
        Pipe& pipe;
        ~Release() { pipe.CloseWriter(); }
    } release{pipe};
    const auto before = Credits();
    const Token old = pipeline.Submit(pipe.fd[0], &accepted, 1, -1, &optional);
    Require(old == 1 && Until([&] { return pipeline.GetStats().kernel_inflight == 1; }),
            "collision fixture did not hold accepted token1");
    CompactionReadPipelineTestPeer::Next(pipeline, old);
    bool invariant = false;
    try {
        (void)pipeline.Submit(pipe.fd[0], &refused, 1, -1, &optional,
                              explicit_owner ? &owner : nullptr);
    } catch (const IoShutdownError& error) { invariant = error.code().value() == EILSEQ; }
    Require(invariant && foreign.error() == 0 && !foreign.closing() &&
            owner.error() == (explicit_owner ? EILSEQ : 0), "collision did not preserve explicit owner isolation");
    const auto held = pipeline.GetStats();
    Require(held.admission_error == EILSEQ && held.transport_error == 0 && held.active == 1 &&
            held.kernel_inflight == 1 && optional.GetStats().inflight == 1 &&
            accepted == 0xa5 && refused == 0xd9, "collision overwrote or retired the existing request");
    pipe.Send(0x79);
    Require(pipeline.Wait(old) == 1 && accepted == 0x79 && refused == 0xd9 &&
            pipeline.GetStats().active == 0 && optional.GetStats().inflight == 0,
            "old request lost its completion after collision");
    Settled(before, 1);
    std::cout << "PASS collision EILSEQ with " << (explicit_owner ? "explicit" : "null") << " owner\n";
}
}  // namespace

extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (fail_next_allocation) {
        fail_next_allocation = false;
        allocation_failed = true;
        throw std::bad_alloc();
    }
    return __real__Znwm(bytes);
}

int main() {
    ::alarm(60);
    try {
        char name[] = "/tmp/axiom-compaction-read-tokens-XXXXXX";
        const char* root = ::mkdtemp(name);
        Require(root != nullptr, "fixture directory");
        struct Remove {
            std::filesystem::path path;
            ~Remove() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
        } remove{root};
        const auto file = remove.path / "source.sst";
        WritePage(file);
        Exhaustion(false);
        Exhaustion(true);
        ReaderFallbackAndException(file);
        Collision(true);
        Collision(false);
        std::cout << "PASS compaction read token namespace, owner isolation and buffer lifetime\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
