#include "axiom/logger.h"
#include "axiom/db.h"
#include "axiom/statistics.h"
#include "async_page_writer.h"
#include "compaction_executor.h"
#include "db_options.h"

#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <set>
#include <signal.h>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
struct HeldWrite {
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    bool used = false;
};
thread_local HeldWrite* held_write = nullptr;
thread_local bool fail_mount_sync = false;
void AfterWrite(ssize_t count) {
    if (count > 0 && held_write && !held_write->used) {
        held_write->used = true; held_write->entered.set_value(); held_write->released.wait();
    }
}
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_writev(int, const iovec*, int);
extern "C" int __real_fdatasync(int);
extern "C" ssize_t __wrap_write(int fd, const void* bytes, size_t count) {
    const auto result = __real_write(fd, bytes, count); AfterWrite(result); return result;
}
extern "C" ssize_t __wrap_writev(int fd, const iovec* vectors, int count) {
    const auto result = __real_writev(fd, vectors, count); AfterWrite(result); return result;
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_mount_sync) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}

namespace axiom {
struct DatabaseFileLifetimeTestPeer {
    static std::shared_ptr<const BucketMetadata> Pin(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& [id, metadata] : db.bucket_metadata_) {
            (void)id;
            if (!metadata->sstable_ids.empty()) return metadata;
        }
        throw std::runtime_error("no physical run to pin for logger lifetime");
    }
    static std::weak_ptr<storage::Mount> Mount(Database& db) { return db.storage_mount_; }
};
}

namespace {
namespace fs = std::filesystem;
using namespace axiom;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.good(), "cannot read logger fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Log(Logger& logger, std::string_view message) { Ok(logger.Log(LogLevel::Info, "fixture", message)); }

void Rotation(const fs::path& root) {
    const auto path = root / "rotating.log";
    FileLoggerOptions options{path.string(), 12, 3, LogLevel::Info};
    std::shared_ptr<Logger> logger, competing;
    Ok(CreateRotatingFileLogger(options, &logger));
    Require(CreateRotatingFileLogger(options, &competing).IsBusy() && !competing, "duplicate logger acquired same path");
    Require(logger->Enabled(LogLevel::Error) && logger->Enabled(LogLevel::Info) &&
            !logger->Enabled(LogLevel::Debug) && !logger->Enabled(LogLevel::Trace), "level threshold mismatch");
    Ok(logger->Log(LogLevel::Debug, "fixture", "not emitted"));
    for (const auto text : {"one", "two\n", "three", "four", "five", "six", "seven"}) Log(*logger, text);
    Ok(logger->Flush());
    Require(Read(path) == "seven\n" && Read(path.string() + ".1") == "five\nsix\n" &&
            Read(path.string() + ".2") == "three\nfour\n" && !fs::exists(path.string() + ".3"),
            "rotation order, newline or retention mismatch");
    for (const auto file : {path.string(), path.string() + ".1", path.string() + ".2"})
        Require(fs::file_size(file) <= options.max_file_bytes, "log exceeded explicit file capacity");
    Require(logger->Log(LogLevel::Info, "fixture", "too-long-record").IsInvalidArgument() &&
            logger->failure_count() == 1 && Read(path) == "seven\n", "oversized record changed existing log");
    Log(*logger, "8"); Ok(logger->Flush()); logger.reset();
    Ok(CreateRotatingFileLogger(options, &logger));
    Log(*logger, "9"); Ok(logger->Flush());
    Require(Read(path) == "seven\n8\n9\n", "reopen did not append existing log");
    logger.reset();
    Require(fs::exists(path.string() + ".lock"), "ownership sidecar removed, permitting split lock identity");

    options = {(root / "single.log").string(), 8, 1, LogLevel::Trace};
    Ok(CreateRotatingFileLogger(options, &logger));
    Log(*logger, "1234567"); Log(*logger, "next"); Ok(logger->Flush());
    Require(Read(options.path) == "next\n" && !fs::exists(options.path + ".1"), "single-file rotation violated retention");
    logger.reset();
    options = {(root / "failed-rotation.log").string(), 8, 2, LogLevel::Info};
    Ok(CreateRotatingFileLogger(options, &logger)); Log(*logger, "1234567");
    fs::create_directory(options.path + ".1");
    Require(!logger->Log(LogLevel::Info, "fixture", "next").ok(), "rotation failure disappeared");
    fs::remove(options.path + ".1");
    Require(logger->Log(LogLevel::Info, "fixture", "next").IsIOError() && logger->failure_count() == 2 &&
            Read(options.path) == "1234567\n", "failed rotation continued with uncertain file accounting");
    logger.reset();
    Ok(CreateRotatingFileLogger(options, &logger)); Log(*logger, "next"); Ok(logger->Flush());
    Require(Read(options.path) == "next\n" && Read(options.path + ".1") == "1234567\n", "recreated sink could not recover rotation");
}
void Concurrent(const fs::path& root) {
    const FileLoggerOptions options{(root / "concurrent.log").string(), 1u << 20, 1, LogLevel::Info};
    std::shared_ptr<Logger> logger;
    Ok(CreateRotatingFileLogger(options, &logger));
    std::vector<std::thread> writers;
    std::atomic<bool> success{true};
    for (unsigned writer = 0; writer < 4; ++writer) writers.emplace_back([&, writer] {
        for (unsigned item = 0; item < 64; ++item) {
            const auto text = "writer=" + std::to_string(writer) + "/item=" + std::to_string(item);
            if (!logger->Log(LogLevel::Info, "fixture", text).ok()) success = false;
        }
    });
    for (auto& writer : writers) writer.join();
    Require(success && logger->failure_count() == 0, "concurrent logger failed");
    Ok(logger->Flush());
    std::istringstream contents(Read(options.path));
    std::set<std::string> records;
    for (std::string line; std::getline(contents, line);)
        Require(records.insert(line).second, "concurrent records duplicated or split");
    Require(records.size() == 256, "concurrent record count changed");
    for (unsigned writer = 0; writer < 4; ++writer)
        for (unsigned item = 0; item < 64; ++item)
            Require(records.count("writer=" + std::to_string(writer) + "/item=" + std::to_string(item)) == 1,
                    "concurrent message bytes interleaved");
}
void InvalidDestinations(const fs::path& root) {
    std::shared_ptr<Logger> logger;
    FileLoggerOptions options;
    Require(CreateRotatingFileLogger(options, &logger).IsInvalidArgument() && !logger, "implicit file logger defaults accepted");
    options = {"relative.log", 100, 1, LogLevel::Info};
    Require(CreateRotatingFileLogger(options, &logger).IsInvalidArgument(), "relative logger destination accepted");
    options.path = (root / "absent" / "file").string();
    Require(!CreateRotatingFileLogger(options, &logger).ok() && !fs::exists(root / "absent"), "logger silently created destination directories");
    const auto target = root / "target";
    { std::ofstream output(target); output << "unchanged"; }
    options.path = (root / "symlink").string();
    fs::create_symlink(target, options.path);
    Require(!CreateRotatingFileLogger(options, &logger).ok() && Read(target) == "unchanged", "logger followed file symlink");
    options.path = (root / "fifo").string();
    Require(::mkfifo(options.path.c_str(), 0600) == 0, "cannot create FIFO fixture");
    Require(!CreateRotatingFileLogger(options, &logger).ok(), "nonregular logger path accepted");
    options.path = target.string(); options.max_file_bytes = 1;
    Require(CreateRotatingFileLogger(options, &logger).IsInvalidArgument() && Read(target) == "unchanged",
            "incompatible smaller log capacity truncated existing data");
    options = {(root / "locked-symlink").string(), 100, 1, LogLevel::Info};
    fs::create_symlink(target, options.path + ".lock");
    Require(!CreateRotatingFileLogger(options, &logger).ok() && Read(target) == "unchanged",
            "logger followed ownership-sidecar symlink");
}
struct RestoreStderr {
    int saved = ::dup(STDERR_FILENO);
    ~RestoreStderr() { if (saved >= 0) { ::dup2(saved, STDERR_FILENO); ::close(saved); } }
};
void StderrAndFailure() {
    std::shared_ptr<Logger> logger;
    int pipefd[2];
    Require(::pipe(pipefd) == 0, "cannot create stderr fixture");
    {
        RestoreStderr restore;
        Require(restore.saved >= 0 && ::dup2(pipefd[1], STDERR_FILENO) >= 0, "cannot redirect stderr fixture");
        Ok(CreateStderrLogger(LogLevel::Info, &logger));
    }
    ::close(pipefd[1]);
    const std::string contract = "[config] optional_compaction_mode=paced\n";
    Log(*logger, contract); Ok(logger->Log(LogLevel::Debug, "fixture", "suppressed"));
    Ok(logger->Flush()); logger.reset();
    std::string actual;
    char buffer[128];
    for (ssize_t n; (n = ::read(pipefd[0], buffer, sizeof(buffer))) > 0;) actual.append(buffer, n);
    ::close(pipefd[0]);
    Require(actual == contract, "stderr sink changed parsed INFO bytes or duplicated newline");
    const int full = ::open("/dev/full", O_WRONLY | O_CLOEXEC);
    Require(full >= 0, "cannot open failing stderr fixture");
    {
        RestoreStderr restore;
        Require(restore.saved >= 0 && ::dup2(full, STDERR_FILENO) >= 0, "cannot redirect failing stderr");
        Ok(CreateStderrLogger(LogLevel::Info, &logger));
    }
    ::close(full);
    Require(!logger->Log(LogLevel::Error, "fixture", "cannot-write").ok() && logger->failure_count() == 1,
            "stderr write failure was hidden");
    class Throws final : public Logger {
    public: Throws() : Logger(LogLevel::Info) {}
    private:
        Status Write(LogLevel, std::string_view, std::string_view) override { throw std::runtime_error("sink threw"); }
        Status FlushSink() override { throw std::runtime_error("flush threw"); }
    } throws;
    Require(throws.Log(LogLevel::Info, "fixture", "value").IsIOError() && throws.Flush().IsIOError() &&
            throws.failure_count() == 2, "custom sink exception escaped or lost failure accounting");
    Ok(throws.Log(LogLevel::Debug, "fixture", "disabled before callback"));
    Require(throws.failure_count() == 2, "disabled log invoked sink");
}
void BrokenPipe() {
    std::cout.flush();
    const auto child = ::fork();
    Require(child >= 0, "cannot fork broken-pipe fixture");
    if (!child) {
        try {
            Require(::signal(SIGPIPE, SIG_DFL) != SIG_ERR, "cannot restore default SIGPIPE disposition");
            sigset_t pipe_signal{};
            ::sigemptyset(&pipe_signal); ::sigaddset(&pipe_signal, SIGPIPE);
            Require(::pthread_sigmask(SIG_UNBLOCK, &pipe_signal, nullptr) == 0, "cannot unblock fixture SIGPIPE");
            int descriptors[2]; Require(::pipe(descriptors) == 0, "cannot create closed-pipe fixture");
            ::close(descriptors[0]);
            std::shared_ptr<Logger> logger;
            {
                RestoreStderr restore;
                Require(restore.saved >= 0 && ::dup2(descriptors[1], STDERR_FILENO) >= 0, "cannot redirect broken stderr");
                Ok(CreateStderrLogger(LogLevel::Info, &logger));
            }
            ::close(descriptors[1]);
            Require(logger->Log(LogLevel::Error, "fixture", "broken-pipe").IsIOError() && logger->failure_count() == 1,
                    "closed stderr pipe did not return a contained error");
            sigset_t mask{}, pending{};
            Require(::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0 && ::sigismember(&mask, SIGPIPE) == 0 &&
                    ::sigpending(&pending) == 0 && ::sigismember(&pending, SIGPIPE) == 0,
                    "logging changed caller mask or retained a generated SIGPIPE");
            Require(::pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr) == 0 && ::raise(SIGPIPE) == 0,
                    "cannot establish caller-owned pending SIGPIPE");
            Require(logger->Log(LogLevel::Error, "fixture", "preserve-pending").IsIOError(), "blocked broken pipe lost error");
            Require(::sigpending(&pending) == 0 && ::sigismember(&pending, SIGPIPE) == 1 &&
                    ::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0 && ::sigismember(&mask, SIGPIPE) == 1,
                    "logger consumed caller-owned pending signal or changed caller mask");
            timespec immediate{};
            Require(::sigtimedwait(&pipe_signal, nullptr, &immediate) == SIGPIPE, "cannot consume fixture's own pending signal");
            Require(::pthread_sigmask(SIG_UNBLOCK, &pipe_signal, nullptr) == 0, "cannot restore fixture signal mask");
            ::_exit(0);
        } catch (const std::exception& error) {
            std::cerr << "broken-pipe child: " << error.what() << std::endl; ::_exit(2);
        }
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "logging to broken stderr terminated the process or changed its SIGPIPE state");
}
void IndependentStderrSinks() {
    using namespace std::chrono_literals;
    int descriptors[2]; Require(::pipe(descriptors) == 0, "cannot create shared-stderr fixture");
    std::shared_ptr<Logger> first, second;
    {
        RestoreStderr restore;
        Require(restore.saved >= 0 && ::dup2(descriptors[1], STDERR_FILENO) >= 0, "cannot redirect shared stderr");
        Ok(CreateStderrLogger(LogLevel::Info, &first)); Ok(CreateStderrLogger(LogLevel::Info, &second));
    }
    ::close(descriptors[1]);
    auto hold = std::make_shared<HeldWrite>();
    std::future<Status> a, b;
    struct Release {
        std::shared_ptr<HeldWrite> state;
        bool done = false;
        ~Release() { if (!done) state->release.set_value(); }
    } cleanup{hold};
    a = std::async(std::launch::async, [&] {
        held_write = hold.get();
        auto status = first->Log(LogLevel::Info, "fixture", "record-A");
        held_write = nullptr; return status;
    });
    Require(hold->entered.get_future().wait_for(5s) == std::future_status::ready, "first sink did not reach real write syscall");
    std::promise<void> starting;
    b = std::async(std::launch::async, [&] {
        starting.set_value(); return second->Log(LogLevel::Info, "fixture", "record-B");
    });
    starting.get_future().wait();
    Require(b.wait_for(100ms) != std::future_status::ready, "independent stderr sink bypassed an unfinished record");
    hold->release.set_value(); cleanup.done = true;
    Ok(a.get()); Ok(b.get()); first.reset(); second.reset();
    std::string records; char buffer[64];
    for (ssize_t count; (count = ::read(descriptors[0], buffer, sizeof(buffer))) > 0;) records.append(buffer, count);
    ::close(descriptors[0]);
    Require(records == "record-A\nrecord-B\n", "independent stderr records interleaved message and newline");
}
Options Fixture() {
    // Existing bounded correctness fixture, separate from benchmark geometry.
    Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
class Recording final : public Logger {
public:
    explicit Recording(bool fail = false, LogLevel level = LogLevel::Info) : Logger(level), fail_(fail) {}
    std::vector<std::string> Messages() const {
        std::lock_guard<std::mutex> lock(mutex_); return messages_;
    }
private:
    Status Write(LogLevel, std::string_view component, std::string_view message) override {
        if (fail_) throw std::runtime_error("diagnostic sink failed");
        std::lock_guard<std::mutex> lock(mutex_);
        messages_.emplace_back(std::string(component) + ":" + std::string(message)); return {};
    }
    Status FlushSink() override {
        if (fail_) throw std::runtime_error("diagnostic flush failed");
        return {};
    }
    const bool fail_;
    mutable std::mutex mutex_;
    std::vector<std::string> messages_;
};
void BackgroundOwnership(const fs::path& root) {
    // Two real asynchronous writes share PageWritePool while borrowing
    // different diagnostic owners. Each has one environmental refusal before
    // a successful retry; no global fault budget or engine setting changes.
    auto first = std::make_shared<Recording>(), second = std::make_shared<Recording>();
    std::atomic<uint64_t> first_failures{0}, second_failures{0};
    IoRetryContext a, b;
    a.SetDiagnostics(DiagnosticContext(first.get(), &first_failures));
    b.SetDiagnostics(DiagnosticContext(second.get(), &second_failures));
    auto write = [&](IoRetryContext& context, const fs::path& path, int error, char byte) {
        struct Fault { std::atomic<bool> armed{true}; int error; } fault{{true}, error};
        context.SetTestFault(+[](void* opaque, const char* site) -> int {
            auto& fault = *static_cast<Fault*>(opaque);
            return std::string_view(site) == "async-pwrite" && fault.armed.exchange(false)
                ? fault.error : 0;
        }, &fault);
        struct Descriptor { int fd; ~Descriptor() { if (fd >= 0) ::close(fd); } } file{
            ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
        Require(file.fd >= 0, "cannot create background diagnostic fixture");
        {
            AsyncPageWriter writer(4096, 2, IoAccount::kFlushWrite,
                AsyncPageWriter::RecyclePolicy::kDiscardAfterWrite,
                AsyncPageWriter::WriteMode::kDisjointOffsets, nullptr, &context);
            auto* bytes = writer.Acquire(); std::memset(bytes, byte, 4096);
            writer.SubmitAt(file.fd, bytes, 4096, 0);
            Require(writer.Drain() == 0, "diagnostic failure changed asynchronous write outcome");
        }
        context.SetTestFault(nullptr, nullptr);
        Require(!fault.armed.load() && Read(path) == std::string(4096, byte),
                "background refusal did not retry the original write");
    };
    auto one = std::async(std::launch::async, [&] { write(a, root / "owner-a", EIO, 'a'); });
    auto two = std::async(std::launch::async, [&] { write(b, root / "owner-b", ENOSPC, 'b'); });
    one.get(); two.get();
    const auto first_records = first->Messages(), second_records = second->Messages();
    Require(first_records.size() == 1 && second_records.size() == 1 &&
            first_records[0].find("[io-retry] async-pwrite errno=" + std::to_string(EIO) + " ") != std::string::npos &&
            second_records[0].find("[io-retry] async-pwrite errno=" + std::to_string(ENOSPC) + " ") != std::string::npos &&
            first_failures == 0 && second_failures == 0,
            "shared write worker emitted diagnostics through another owner's sink");

    auto failing = std::make_shared<Recording>(true);
    std::atomic<uint64_t> failed_records{0}; IoRetryContext failed;
    failed.SetDiagnostics(DiagnosticContext(failing.get(), &failed_records));
    write(failed, root / "owner-failure", EIO, 'f');
    Require(failed_records == 1 && failing->failure_count() == 1 &&
            first->Messages() == first_records && second->Messages() == second_records,
            "reused write worker retained an earlier owner or lost sink failure accounting");

    auto errors_only = std::make_shared<Recording>(false, LogLevel::Error);
    DiagnosticContext quiet(errors_only.get()); bool formatted = false;
    quiet.Log(LogLevel::Info, "fixture", [&](std::ostream&) { formatted = true; });
    Require(!formatted && errors_only->Messages().empty(), "disabled diagnostic evaluated its formatter");
    errno = EDOM;
    a.diagnostics().Log(LogLevel::Info, "fixture", [](std::ostream& log) {
        log << "incomplete-record";
        log.setstate(std::ios::badbit);
    });
    Require(errno == EDOM && first_failures == 1 && first->Messages() == first_records,
            "failed formatting emitted a partial record, lost its counter, or changed errno");

    // Executor worker tasks and destructor summaries retain the explicit
    // constructor owner after the submitting thread has left its scope.
    {
        CompactionExecutor executor(2, 2, 2, OptionalCompactionMode::kLegacy, a.diagnostics());
        DiagnosticScope unrelated(b.diagnostics());
        executor.Run(2, [](size_t ordinal) {
            LogCurrentDiagnostic(LogLevel::Info, "executor-fixture", [&](std::ostream& log) {
                log << "owned-task=" << ordinal;
            });
        });
    }
    size_t owned_tasks = 0;
    for (const auto& record : first->Messages())
        owned_tasks += record.find("executor-fixture:owned-task=") == 0;
    Require(owned_tasks == 2 && second->Messages() == second_records,
            "executor diagnostics followed the submitting thread instead of their owner");
}
void EscapedMountOwnership(const fs::path& root) {
    // Reuse the bounded public correctness geometry and the existing 128 MiB
    // file-backed pool fixture. This is a native engine test with native keys.
    auto options = Fixture(); options.disable_wal = true;
    options.logger = std::make_shared<Recording>(true);
    std::weak_ptr<Logger> sink_lifetime = options.logger;
    DatabaseConfig config;
    Ok(BuildPublicDatabaseConfig(options, (root / "escaped-db").string(), &config));
    config.column_family_key_space = false;
    options.logger.reset();
    config.storage = {storage::Backend::PrewrittenFile, (root / "escaped-pool").string()};
    storage::CreatePrewrittenFile(config.storage.path, 128ull << 20);
    std::shared_ptr<const BucketMetadata> pin;
    std::weak_ptr<storage::Mount> mount_lifetime;
    {
        Database database(config);
        config.logger.reset();
        const std::string key = "retained-file", value = "retained-value";
        const auto error = database.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                                       reinterpret_cast<const uint8_t*>(value.data()), value.size());
        Require(!error, "cannot populate escaped mount fixture");
        database.ForceFlush();
        pin = DatabaseFileLifetimeTestPeer::Pin(database);
        mount_lifetime = DatabaseFileLifetimeTestPeer::Mount(database);
        database.Shutdown();
    }
    Require(!mount_lifetime.expired() && !sink_lifetime.expired(),
            "physical-file pin outlived its diagnostic owner");
    auto surviving_sink = sink_lifetime.lock();
    const uint64_t before = surviving_sink->failure_count();
    {
        struct Failure { Failure() { fail_mount_sync = true; } ~Failure() { fail_mount_sync = false; } } failure;
        pin.reset();
    }
    Require(mount_lifetime.expired() && surviving_sink->failure_count() == before + 1,
            "escaped mount did not contain and record its final sync/logging failure");
    surviving_sink.reset();
    Require(sink_lifetime.expired(), "escaped mount leaked its owned logger");
}
void DatabaseOwnershipAndIsolation(const fs::path& root) {
    auto first = std::make_shared<Recording>(), second = std::make_shared<Recording>();
    auto first_options = Fixture(), second_options = Fixture();
    first_options.logger = first; second_options.logger = second;
    std::unique_ptr<DB> a, b;
    Ok(DB::Open(first_options, (root / "a").string(), &a));
    const auto a_start = first->Messages();
    Require(!a_start.empty(), "native startup did not use runtime Logger");
    bool contract_line = false;
    for (const auto& line : a_start)
        contract_line |= line.find("database:[config] optional_compaction_mode=") == 0;
    Require(contract_line, "owned startup configuration log missing");
    Ok(DB::Open(second_options, (root / "b").string(), &b));
    Require(first->Messages() == a_start && !second->Messages().empty(), "database loggers shared mutable routing state");
    uint64_t failures = UINT64_MAX;
    Require(a->GetIntProperty("axiom.logger-errors", &failures) && failures == 0, "healthy logger reported failures");
    struct FixedClock : Clock { uint64_t NowMicros() const noexcept override { return 123456; } };
    auto clock = std::make_shared<FixedClock>();
    Options loaded; loaded.logger = second; loaded.clock = clock;
    Ok(LoadOptions((root / "a").string(), &loaded));
    Require(loaded.logger == second && loaded.clock == clock &&
            loaded.memory_budget_bytes == first_options.memory_budget_bytes &&
            loaded.routing_bits == first_options.routing_bits, "LoadOptions changed runtime callbacks or recorded geometry");
    for (const auto& entry : fs::directory_iterator(root / "a")) {
        if (entry.path().filename().string().find("OPTIONS-") == 0)
            Require(Read(entry.path()).find("logger") == std::string::npos, "runtime sink persisted in OPTIONS");
    }
    Require(!fs::exists(root / "a" / "LOG") && !fs::exists(root / "b" / "LOG"), "default logging created a database log file");
    const auto b_start = second->Messages();
    WriteOptions write; write.sync = true;
    Ok(a->Put(write, "key", "a")); Ok(a->Close()); a.reset();
    Require(first->Messages().size() > a_start.size() && second->Messages() == b_start,
            "shutdown logs used the wrong database sink");
    Ok(b->Put(write, "key", "b")); Ok(b->Close()); b.reset();

    auto failing = std::make_shared<Recording>(true);
    auto options = Fixture(); options.logger = failing;
    const auto path = (root / "failure").string();
    Ok(DB::Open(options, path, &a));
    Require(a->GetIntProperty("axiom.logger-errors", &failures) && failures > 0 && failing->failure_count() > 0,
            "sink failure was not observable separately from database outcome");
    StatisticsSnapshot statistics;
    Ok(CollectStatistics(*a, &statistics));
    std::string prometheus;
    Ok(FormatPrometheus(statistics, &prometheus));
    Require(statistics.logger_errors == failures &&
            prometheus.find("\naxiom_logger_errors_total " + std::to_string(failures) + "\n") != std::string::npos,
            "diagnostic failure count changed between native property, snapshot and Prometheus export");
    Ok(a->Put(write, "durable", "success-despite-diagnostic-failure"));
    Ok(a->SyncWAL()); Ok(a->Close()); a.reset();
    options.logger = first;
    Ok(DB::Open(options, path, &a));
    std::vector<uint8_t> value;
    Ok(a->Get({}, "durable", &value));
    Require(std::string(value.begin(), value.end()) == "success-despite-diagnostic-failure",
            "logging failure changed committed data or recovery");
    Ok(a->Close());
}
}

int main() {
    char pattern[] = "/tmp/axiom-logger-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        Rotation(root);
        Concurrent(root);
        InvalidDestinations(root);
        StderrAndFailure();
        BrokenPipe();
        IndependentStderrSinks();
        BackgroundOwnership(root);
        EscapedMountOwnership(root);
        DatabaseOwnershipAndIsolation(root / "databases");
        fs::remove_all(root);
        std::cout << "PASS logger levels, exact INFO bytes, concurrent records, bounded rotation, path ownership and failure isolation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
