#include "compaction_read_pipeline.h"
#include "io_account.h"
#include "io_retry.h"
#include "optional_compaction_io.h"
#include "record_page.h"
#include "sorted_run_reader.h"

#include <liburing.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace {
using namespace axiom;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return predicate();
}
struct Pipe {
    int fd[2]{-1, -1};
    Pipe() { Require(::pipe2(fd, O_CLOEXEC) == 0, "pipe fixture"); }
    void Release() { if (fd[1] >= 0) { ::close(fd[1]); fd[1] = -1; } }
    ~Pipe() { Release(); if (fd[0] >= 0) ::close(fd[0]); }
};
enum class Fault { kSecondSubmit, kFirstSubmit, kPeek, kPoll };
struct Hook {
    Fault fault = Fault::kSecondSubmit;
    int refusal = -EIO;
    std::atomic<unsigned> submissions{0};
    std::atomic<unsigned> fired{0};
    std::atomic<bool> released{false};
    std::atomic<bool> premature_exit{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool second_entered = false;
    bool allow_refusal = false;
    void AllowRefusal() {
        { std::lock_guard<std::mutex> lock(mutex); allow_refusal = true; }
        changed.notify_all();
    }
};
std::atomic<Hook*> active{nullptr};
class FailingDiagnostic final : public Logger {
public:
    FailingDiagnostic() : Logger(LogLevel::Info) {}
    std::atomic<uint64_t> records{0};
private:
    Status Write(LogLevel, std::string_view, std::string_view) override {
        ++records;
        throw std::runtime_error("fixture diagnostic sink refusal");
    }
};
IoScheduler::ClassStats Credits() {
    return IoScheduler::Instance().GetStats().classes[static_cast<size_t>(IoAccount::kCompactRead)];
}
void Settled(const IoScheduler::ClassStats& before, uint64_t grants) {
    const auto after = Credits();
    Require(after.grants == before.grants + grants && after.inflight == before.inflight &&
            after.inflight_units == before.inflight_units && after.queued == before.queued,
            "scheduler credits leaked or settled twice");
}
}

extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __real___io_uring_get_cqe(io_uring*, io_uring_cqe**, unsigned, unsigned, sigset_t*) noexcept;
extern "C" int __real_poll(pollfd*, nfds_t, int);
extern "C" void __real_io_uring_queue_exit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* hook = active.load(std::memory_order_acquire);
    if (!hook) return __real_io_uring_submit(ring);
    const unsigned call = ++hook->submissions;
    if (hook->fault == Fault::kFirstSubmit && call == 1) {
        ++hook->fired;
        return hook->refusal;
    }
    if (hook->fault == Fault::kSecondSubmit && call == 2) {
        std::unique_lock<std::mutex> lock(hook->mutex);
        hook->second_entered = true;
        hook->changed.notify_all();
        hook->changed.wait(lock, [&] { return hook->allow_refusal; });
        ++hook->fired;
        return hook->refusal;
    }
    return __real_io_uring_submit(ring);
}
extern "C" int __wrap___io_uring_get_cqe(io_uring* ring, io_uring_cqe** cqe,
    unsigned submit, unsigned wait, sigset_t* mask) noexcept {
    auto* hook = active.load(std::memory_order_acquire);
    if (hook && hook->fault == Fault::kPeek && hook->submissions.load() != 0 &&
        submit == 0 && wait == 0 && hook->fired.fetch_add(1) == 0) {
        *cqe = nullptr;
        return -EIO;
    }
    return __real___io_uring_get_cqe(ring, cqe, submit, wait, mask);
}
extern "C" int __wrap_poll(pollfd* descriptors, nfds_t count, int timeout) {
    auto* hook = active.load(std::memory_order_acquire);
    if (hook && hook->fault == Fault::kPoll && count == 2 && hook->submissions.load() != 0 &&
        hook->fired.fetch_add(1) == 0) {
        errno = ENOMEM;
        return -1;
    }
    return __real_poll(descriptors, count, timeout);
}
extern "C" void __wrap_io_uring_queue_exit(io_uring* ring) noexcept {
    if (auto* hook = active.load(std::memory_order_acquire)) {
        if (hook->fault != Fault::kFirstSubmit && hook->submissions.load() != 0 && !hook->released.load())
            hook->premature_exit.store(true);
    }
    __real_io_uring_queue_exit(ring);
}

namespace {
bool SubmissionAdmission(int refusal) {
    Hook hook;
    hook.refusal = refusal;
    active.store(&hook);
    OptionalCompactionIo optional([] { return OptionalCompactionIo::Control{}; },
        OptionalCompactionIo::Scheduling::kReadyPriority);
    OptionalCompactionIo::Capacity capacity(&optional, 3);
    Pipe pipe;
    auto pipeline = std::make_unique<CompactionReadPipeline>(3);
    if (!pipeline->available()) { active.store(nullptr); return false; }
    std::thread admitting, waiting;
    struct Cleanup {
        Hook& hook; Pipe& pipe; std::thread& admitting; std::thread& waiting;
        ~Cleanup() {
            hook.AllowRefusal(); hook.released.store(true); pipe.Release();
            if (admitting.joinable()) admitting.join();
            if (waiting.joinable()) waiting.join();
        }
    } cleanup{hook, pipe, admitting, waiting};
    const auto before = Credits();
    std::array<unsigned char, 3> bytes{};
    const auto first = pipeline->Submit(pipe.fd[0], &bytes[0], 1, -1, &optional);
    Require(first && Until([&] { return pipeline->GetStats().kernel_inflight == 1; }), "first read was not accepted");
    const auto second = pipeline->Submit(pipe.fd[0], &bytes[1], 1, -1, &optional);
    {
        std::unique_lock<std::mutex> lock(hook.mutex);
        Require(hook.changed.wait_for(lock, std::chrono::seconds(3), [&] { return hook.second_entered; }),
                "second submit did not reach fault boundary");
    }
    uint64_t third = 0;
    admitting = std::thread([&] { third = pipeline->Submit(pipe.fd[0], &bytes[2], 1, -1, &optional); });
    Require(Until([&] { return pipeline->GetStats().active == 3 &&
                               Credits().grants == before.grants + 2 &&
                               IoScheduler::Instance().GetStats().bg_inflight_units == 2; }),
            "late producer did not reach the full scheduler admission budget");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    hook.AllowRefusal();
    const int expected_error = refusal < 0 ? -refusal : EIO;
    Require(pipeline->Wait(second) == -expected_error, "refused request did not return its transport error");
    admitting.join();
    Require(Credits().queue_ns > before.queue_ns,
            "fixture did not actually wait inside scheduler admission");
    Require(third != 0 && pipeline->Wait(third) == -expected_error,
            "late scheduler grant was queued to the exited/degraded worker");
    Require(!pipeline->available() && pipeline->Submit(pipe.fd[0], &bytes[1], 1, -1) == 0,
            "degraded transport admitted new async work");
    std::atomic<bool> returned{false};
    ssize_t result = -1;
    waiting = std::thread([&] { result = pipeline->Wait(first); returned.store(true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    Require(!returned.load() && optional.GetStats().inflight == 1,
            "degradation released a still-accepted read or optional permit");
    hook.released.store(true);
    const unsigned char payload = 0x97;
    Require(::write(pipe.fd[1], &payload, 1) == 1, "release accepted pipe read");
    pipe.Release();
    waiting.join();
    Require(result == 1 && bytes[0] == payload, "accepted read lost its own completion");
    const auto stats = pipeline->GetStats();
    Require(stats.active == 0 && stats.kernel_inflight == 0 && stats.submitted == 3 &&
            stats.completed == 3 && stats.transport_error == expected_error &&
            optional.GetStats().inflight == 0, "degraded pipeline failed to settle every token");
    pipeline.reset();
    Require(!hook.premature_exit.load(), "ring exited before borrowed buffers drained");
    Settled(before, 3);
    active.store(nullptr);
    std::cout << "PASS submit refusal " << refusal << " with late scheduler admission\n";
    return true;
}

void CompletionFailure(Fault fault) {
    Hook hook;
    hook.fault = fault;
    active.store(&hook);
    OptionalCompactionIo optional([] { return OptionalCompactionIo::Control{}; });
    OptionalCompactionIo::Capacity capacity(&optional, 1);
    Pipe pipe;
    auto sink = std::make_shared<FailingDiagnostic>();
    auto unrelated_sink = std::make_shared<FailingDiagnostic>();
    std::atomic<uint64_t> diagnostic_failures{0};
    DiagnosticScope unrelated(DiagnosticContext(unrelated_sink.get()));
    auto pipeline = std::make_unique<CompactionReadPipeline>(1,
        DiagnosticContext(sink.get(), &diagnostic_failures));
    Require(pipeline->available(), "completion fixture ring unavailable");
    std::thread joining;
    struct Cleanup {
        Hook& hook; Pipe& pipe; std::thread& joining;
        ~Cleanup() { hook.released.store(true); pipe.Release(); if (joining.joinable()) joining.join(); }
    } cleanup{hook, pipe, joining};
    const auto before = Credits();
    unsigned char byte = 0;
    const auto token = pipeline->Submit(pipe.fd[0], &byte, 1, -1, &optional);
    Require(token && Until([&] { return !pipeline->available(); }), "completion transport did not degrade");
    std::atomic<bool> returned{false};
    ssize_t result = -1;
    if (fault == Fault::kPeek)
        joining = std::thread([&] { result = pipeline->Wait(token); returned.store(true); });
    else
        joining = std::thread([owned = std::move(pipeline), &returned]() mutable { owned.reset(); returned.store(true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    Require(!returned.load() && optional.GetStats().inflight == 1,
            "failed completion transport released its buffer/permit before CQE");
    hook.released.store(true);
    const unsigned char payload = 0x42;
    Require(::write(pipe.fd[1], &payload, 1) == 1, "release completion fixture");
    pipe.Release();
    joining.join();
    Require(byte == payload && (fault != Fault::kPeek || result == 1), "completion transport changed accepted bytes");
    pipeline.reset();
    Require(hook.fired.load() != 0 && !hook.premature_exit.load() && optional.GetStats().inflight == 0,
            "completion fault or destructor drain was not witnessed");
    Require(sink->records.load() != 0 && diagnostic_failures.load() == sink->records.load() &&
            sink->failure_count() == sink->records.load() && unrelated_sink->records.load() == 0,
            "pipeline diagnostic failure escaped or used a different owner's sink");
    Settled(before, 1);
    active.store(nullptr);
    std::cout << "PASS " << (fault == Fault::kPeek ? "peek failure / Wait" : "poll failure / destructor") << " drain\n";
}

void WritePage(const std::filesystem::path& path, unsigned char key) {
    std::array<uint8_t, 4096> page{};
    WriteRecordPageHeader(page.data(), 2, false);
    EncodedRecordHeader header;
    Require(header.Encode(1, 0, 1, 1, 0, RecordType::kPut), "encode raw reader fixture");
    size_t position = 2;
    for (size_t i = 0; i < header.key_length_bytes; ++i) page[position++] = header.key_length[i];
    page[position++] = key;
    for (size_t i = 0; i < header.metadata_bytes; ++i) page[position++] = header.metadata[i];
    page[position] = key + 1;
    const int fd = ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    Require(fd >= 0, "open raw reader fixture");
    const ssize_t written = ::write(fd, page.data(), page.size());
    const int synced = ::fdatasync(fd);
    ::close(fd);
    Require(written == static_cast<ssize_t>(page.size()) && synced == 0, "write raw reader fixture");
}
void OpenReader(SortedRunReader& reader, const std::vector<std::string>& files,
                CompactionReadPipeline* pipeline = nullptr) {
    Require(reader.Open(files, "", false, 0, pipeline != nullptr, pipeline, 4096, nullptr, 1, 0, 0, 1, 0),
            "open reader fixture");
}
void ReaderCorruption(const std::filesystem::path& directory) {
    const auto first = directory / "first.sst", second = directory / "second.sst";
    for (bool middle : {false, true}) {
        WritePage(first, 'a'); WritePage(second, 'b');
        SortedRunReader reader;
        OpenReader(reader, middle ? std::vector<std::string>{first.string(), second.string()} :
                                   std::vector<std::string>{first.string()});
        Require(::truncate(first.c_str(), 0) == 0, "truncate opened SST");
        std::vector<uint8_t> key, value;
        Require(!reader.Next(key, value) && reader.Status() == std::errc::illegal_byte_sequence,
                "truncated SST became clean EOF or skipped to its successor");
    }
    WritePage(first, 'a'); WritePage(second, 'b');
    SortedRunReader reader;
    OpenReader(reader, {first.string(), second.string()});
    Require(::unlink(second.c_str()) == 0, "remove next SST fixture");
    std::vector<uint8_t> key, value;
    Require(reader.Next(key, value) && key == std::vector<uint8_t>{'a'}, "lost intact first SST record");
    Require(!reader.Next(key, value) && reader.Status() == std::errc::illegal_byte_sequence,
            "missing rollover SST became clean EOF");
    std::cout << "PASS last/middle SST truncation and missing rollover status\n";
}
struct OpenFault {
    const char* site;
    int error;
    bool permanent = false;
    unsigned attempts = 0;
    static int Inject(void* argument, const char* site) {
        auto& fault = *static_cast<OpenFault*>(argument);
        if (std::strcmp(site, fault.site) != 0) return 0;
        return fault.attempts++ == 0 || fault.permanent ? fault.error : 0;
    }
};
void ReaderOpenFailures(const std::filesystem::path& directory) {
    const auto first = directory / "open-first.sst", second = directory / "open-second.sst";
    const auto open = [&](SortedRunReader& reader, bool two = true) {
        return reader.Open(two ? std::vector<std::string>{first.string(), second.string()} :
                                 std::vector<std::string>{first.string()},
                           "", false, 0, false, nullptr, 4096, nullptr, 1, 0, 0, 1, 0);
    };
    for (bool later : {false, true}) for (unsigned damage = 0; damage < 4; ++damage) {
        WritePage(first, 'a'); WritePage(second, 'b');
        const auto target = later ? second : first;
        if (damage == 0 || damage == 3) std::filesystem::remove(target);
        if (damage == 1) std::filesystem::resize_file(target, 0);
        if (damage == 2) std::filesystem::resize_file(target, 2048);
        if (damage == 3) std::filesystem::create_directory(target);
        SortedRunReader reader;
        Require(!open(reader) && reader.Status() == std::errc::illegal_byte_sequence,
                "invalid required SST at Open became clean EOF or generic I/O error");
        reader.Close();
        std::filesystem::remove_all(target);
    }
    WritePage(first, 'a');
    for (const char* site : {"cmp-sst-stat", "cmp-sst-open"}) {
        {
            OpenFault fault{site, EIO};
            IoRetryContext context;
            context.SetTestFault(OpenFault::Inject, &fault);
            IoRetryScope scope(&context);
            SortedRunReader reader;
            Require(open(reader, false) && fault.attempts == 2 && context.error() == 0,
                    "recoverable initial SST refusal did not retry at its failed step");
            std::vector<uint8_t> key, value;
            Require(reader.Next(key, value) && key == std::vector<uint8_t>{'a'},
                    "initial SST refusal recovery changed records");
        }
        {
            OpenFault fault{site, EIO, true};
            IoRetryContext context;
            context.SetTestFault(OpenFault::Inject, &fault);
            context.BeginClose();
            IoRetryScope scope(&context);
            SortedRunReader reader;
            bool terminal = false;
            try { (void)open(reader, false); }
            catch (const IoShutdownError& failure) { terminal = failure.code().value() == EIO; }
            Require(terminal && fault.attempts == 1 && context.error() == EIO,
                    "terminal initial SST refusal lost its transport error");
        }
        {
            OpenFault fault{site, ENOENT};
            IoRetryContext context;
            context.SetTestFault(OpenFault::Inject, &fault);
            IoRetryScope scope(&context);
            SortedRunReader reader;
            Require(!open(reader, false) && fault.attempts == 1 &&
                        reader.Status() == std::errc::illegal_byte_sequence,
                    "missing required SST at syscall boundary lost corruption status");
        }
    }
    {
        OpenFault fault{"cmp-reader-mmap", ENOMEM};
        IoRetryContext context;
        context.SetTestFault(OpenFault::Inject, &fault);
        IoRetryScope scope(&context);
        SortedRunReader reader;
        Require(!open(reader, false) && fault.attempts == 1 &&
                    reader.Status() == std::errc::not_enough_memory,
                "initial reader allocation refusal lost its status");
    }
    std::cout << "PASS before-Open required extents, initial syscall retry/close and allocation status\n";
}
struct DataFault {
    bool terminal = false;
    std::atomic<unsigned> attempts{0};
    static int Inject(void* argument, const char* site) {
        auto& fault = *static_cast<DataFault*>(argument);
        if (std::strcmp(site, "cmp-pread") != 0) return 0;
        const unsigned attempt = fault.attempts.fetch_add(1);
        return fault.terminal || attempt < 2 ? EIO : 0;
    }
};
void ReaderFallback(const std::filesystem::path& directory, bool terminal) {
    const auto file = directory / "fallback.sst";
    WritePage(file, 'k');
    Hook hook;
    hook.fault = Fault::kFirstSubmit;
    hook.released.store(true);
    active.store(&hook);
    CompactionReadPipeline pipeline(1);
    Require(pipeline.available(), "fallback fixture ring unavailable");
    DataFault data;
    data.terminal = terminal;
    IoRetryContext context;
    context.SetTestFault(DataFault::Inject, &data);
    IoRetryScope scope(&context);
    SortedRunReader reader;
    OpenReader(reader, {file.string()}, &pipeline);
    reader.PrimePrefetch();
    Require(Until([&] { return !pipeline.available(); }), "prefetch submit refusal not observed");
    if (terminal) context.BeginClose();
    std::vector<uint8_t> key, value;
    bool failed_close = false;
    try {
        Require(reader.Next(key, value) && key == std::vector<uint8_t>{'k'}, "sync fallback changed bytes");
    } catch (const IoShutdownError& error) { failed_close = error.code().value() == EIO; }
    Require(failed_close == terminal && data.attempts.load() == (terminal ? 1u : 3u),
            "fallback changed normal retry or terminal-close error policy");
    reader.Close();
    Require(pipeline.GetStats().active == 0 && pipeline.GetStats().kernel_inflight == 0,
            "fallback left an accepted prefetch");
    active.store(nullptr);
    std::cout << "PASS degraded prefetch / " << (terminal ? "terminal error" : "normal data retry") << '\n';
}
}

int main() {
    ::alarm(30);
    char pattern[] = "/tmp/axiom-compaction-read-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 1;
    struct Remove {
        std::filesystem::path path;
        ~Remove() { std::error_code error; std::filesystem::remove_all(path, error); }
    } remove{directory};
    try {
        // Separate direct correctness fixture: two 4 KiB admission units make
        // the late producer genuinely wait inside IoScope, without any DB or
        // benchmark options/configuration edits.
        Require(::setenv("AXIOM_IO_SCHED_MODE", "latency", 1) == 0 &&
                ::setenv("AXIOM_IO_BG_FLOOR_UNITS", "2", 1) == 0 &&
                ::setenv("AXIOM_IO_BG_CAP_UNITS", "2", 1) == 0, "select fixture admission geometry");
        if (!SubmissionAdmission(-EIO)) return 77;
        Require(SubmissionAdmission(-EAGAIN) && SubmissionAdmission(0), "ring unavailable");
        CompletionFailure(Fault::kPeek);
        CompletionFailure(Fault::kPoll);
        ReaderCorruption(directory);
        ReaderOpenFailures(directory);
        ReaderFallback(directory, false);
        ReaderFallback(directory, true);
        return 0;
    } catch (const std::exception& error) {
        active.store(nullptr);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
