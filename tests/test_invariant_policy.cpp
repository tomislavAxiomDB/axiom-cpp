#include "axiom/db.h"
#include "background_error_fixture.h"
#include "column_family_registry.h"
#include "database.h"
#include "uring_read.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static auto HoldActive(DB& db) {
        auto& native = Native(db);
        return Database::ActiveSetLock(native.shutdown_io_, native.active_set_mutex_);
    }
    static void SealActive(DB& db) {
        auto* active = Native(db).active_memtable_set_.load(std::memory_order_acquire);
        if (!active || !active->GetSequenceRange())
            throw std::runtime_error("missing seeded active owner");
        active->Lock();
    }
    static uint64_t WalPosition(DB& db) {
        return Native(db).wal_ring_enq_.position.load(std::memory_order_acquire);
    }
    static bool TerminalNotified(DB& db) {
        auto& native = Native(db);
        return native.shutdown_flag_.load(std::memory_order_acquire) && native.RoutingStateRequiresReopen();
    }
    struct PauseCompactions {
        Database& native;
        std::unique_lock<std::mutex> manual;
        explicit PauseCompactions(Database& owner)
            : native(owner), manual(native.manual_compaction_mutex_) {
            {
                std::lock_guard<std::mutex> claim(native.compacting_mutex_);
                if (native.manual_compaction_active_.exchange(true, std::memory_order_acq_rel))
                    throw std::runtime_error("another manual compaction owner");
            }
            try {
                std::unique_lock<std::mutex> wait(native.compaction_cv_mutex_);
                if (!native.compaction_cv_.wait_for(wait, std::chrono::seconds(10), [&] {
                    return native.in_flight_compactions_.load(std::memory_order_acquire) == 0 &&
                           native.active_compaction_work_.load(std::memory_order_acquire) == 0;
                })) throw std::runtime_error("read-fault compaction owners did not drain");
            } catch (...) { Resume(); throw; }
        }
        void Resume() noexcept {
            native.manual_compaction_active_.store(false, std::memory_order_release);
            native.compaction_cv_.notify_all(); native.flush_backlog_cv_.notify_all();
        }
        ~PauseCompactions() { Resume(); }
    };
    struct ReadFaultHold {
        // Drain admitted claims before taking the metadata writer lease. A
        // source may still be retiring after its last metadata publication.
        PauseCompactions pause;
        Database::ReadMetadataDomain::Retired retired;
        std::unique_lock<std::shared_mutex> writer;
        explicit ReadFaultHold(DB& db)
            : pause(Native(db)), writer(pause.native.bucket_metadata_mutex_) {}
        ~ReadFaultHold() {
            // Retired views can release physical/cache owners. Destroy them
            // outside the writer lock, then let pause resume ordinary claims.
            writer.unlock();
            retired.clear();
        }
        void BreakReadView() {
            auto& native = pause.native;
            if (!native.trlmap_authoritative_ || !native.config_.trlmap_routed_reads)
                throw std::runtime_error("fixture routing replay is not authoritative");
            const auto* view = native.read_metadata_.PublishedForWriter();
            if (!view) throw std::runtime_error("fixture has no published read image");
            const std::string key = ColumnFamilyRegistry::Prefix(0) + "seed";
            const auto* bytes = reinterpret_cast<const uint8_t*>(key.data());
            const auto routes = native.trl_map_->Get(bytes, key.size());
            absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8> leases;
            bool unresolved = false;
            native.ResolveReadLeases(*view, bytes, key.size(), routes.data(), routes.size(),
                                     leases, unresolved);
            if (routes.empty() || leases.empty() || unresolved)
                throw std::runtime_error("fixture seed has no healthy authoritative route");
            auto broken = std::make_unique<Database::PublishedReadMetadata>(*view);
            broken->buckets.clear();
            // No page read warms the cache. Keep committed metadata/files
            // intact and prevent a healthy publisher replacing this fault
            // until the actual public Get/MultiGet has observed it.
            retired = native.read_metadata_.Publish(std::move(broken));
        }
    };
    struct ReadFaultWindow {
        // A public call takes its family lease before entering native code.
        // Keep the publication hold on another thread so the fixture does not
        // introduce metadata -> families (the reverse of normal ownership).
        std::mutex mutex;
        std::condition_variable changed;
        bool ready = false, released = false;
        std::exception_ptr failure;
        std::thread worker;
        ReadFaultWindow(DB& db, bool break_view) {
            worker = std::thread([this, &db, break_view] {
                try {
                    ReadFaultHold hold(db);
                    if (break_view) hold.BreakReadView();
                    std::unique_lock<std::mutex> lock(mutex);
                    ready = true;
                    changed.notify_all();
                    changed.wait(lock, [&] { return released; });
                    // lock unwinds before hold: no fixture gate is retained
                    // while releasing metadata, retired files or pause.
                } catch (...) {
                    std::lock_guard<std::mutex> lock(mutex);
                    failure = std::current_exception();
                    ready = true;
                    changed.notify_all();
                }
            });
            try {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return ready; });
                if (failure) std::rethrow_exception(failure);
            } catch (...) { Release(); throw; }
        }
        void Release() noexcept {
            {
                std::lock_guard<std::mutex> lock(mutex);
                released = true;
            }
            changed.notify_all();
            if (worker.joinable()) worker.join();
        }
        ~ReadFaultWindow() { Release(); }
    };
    static bool PinsReleased(DB& db) {
        auto& native = Native(db);
        for (const auto& count : native.bucket_reader_refs_)
            if (count.load(std::memory_order_acquire)) return false;
        for (auto& shard : native.fd_cache_->shards) {
            std::lock_guard<std::mutex> lock(shard.mu);
            for (const auto& [key, entry] : shard.map) {
                (void)key;
                if (entry->refs) return false;
            }
        }
        return true;
    }
    static bool Joined(DB& db) {
        auto& native = Native(db);
        if (!native.shutdown_complete_.load() || native.in_flight_flushes_.load() ||
            native.in_flight_compactions_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests()) return false;
        for (const auto& worker : native.flush_threads_) if (worker.joinable()) return false;
        for (const auto& worker : native.compaction_threads_) if (worker.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
};
}

namespace {
using namespace axiom;
namespace fs = std::filesystem;
void Require(bool value, const std::string& reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    bool Contains(const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        return text_.find(text) != std::string::npos;
    }
private:
    Status Write(LogLevel, std::string_view component, std::string_view message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        text_.append(component).push_back(':'); text_.append(message); return {};
    }
    std::mutex mutex_;
    std::string text_;
};
struct ReadFault {
    dev_t device = 0;
    ino_t inode = 0;
    int error = 0;
    std::atomic<unsigned> calls{0};
};
std::atomic<ReadFault*> read_fault{nullptr};
struct FaultScope {
    explicit FaultScope(ReadFault& fault) { read_fault.store(&fault, std::memory_order_release); }
    ~FaultScope() { read_fault.store(nullptr, std::memory_order_release); }
};
void Model(DB& db) {
    for (const auto& [key, expected] : std::map<std::string, std::string>{
             {"seed", "committed"}, {"wal-only", "acknowledged"}}) {
        std::vector<uint8_t> value; Ok(db.Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "reopen changed acknowledged value");
    }
    std::vector<uint8_t> value;
    Require(db.Get({}, "refused", &value).IsNotFound(), "refused mutation was replayed");
}
void Seed(const Options& options, const fs::path& path, std::unique_ptr<DB>& db) {
    Ok(DB::Open(options, path.string(), &db));
    Ok(db->Put({}, "seed", "committed")); Ok(db->Flush()); Ok(db->Close()); db.reset();
    // A clean reopen proves the real routing image before the fault. No Get
    // warms a page cache before the pinned-pread cases below.
    Ok(DB::Open(options, path.string(), &db));
    Ok(db->Put({}, "wal-only", "acknowledged")); Ok(db->SyncWAL());
}
void Helpers() {
    IoRetryContext owner, other;
    auto log = std::make_shared<Capture>(), other_log = std::make_shared<Capture>();
    owner.SetDiagnostics(DiagnosticContext(log.get()));
    other.SetDiagnostics(DiagnosticContext(other_log.get()));
    other.SetAbortOnInvariantViolation(true);
    Require(!owner.abort_on_invariant_violation(), "native policy default is not false");
    // An unrelated owner on this thread must not override an explicit owner.
    {
        IoRetryScope scope(&other);
        try { FailInvariant("explicit-owner", &owner); }
        catch (const IoShutdownError& error) { Require(error.code().value() == EILSEQ, "invariant lost EILSEQ"); }
    }
    Require(owner.closing() && owner.error() == EILSEQ && !other.closing() && !other.error(),
            "invariant affected another owner");
    Require(log->Contains("invariant:[explicit-owner]") && !other_log->Contains("explicit-owner"),
            "invariant diagnostic escaped its owner");
    Require(owner.Resume() == IoRetryContext::ResumeResult::kTerminal, "Resume cleared invariant failure");
    try { FailIoTerminal(ENOSPC, "later-storage-error", &owner); }
    catch (const IoShutdownError& error) { Require(error.code().value() == ENOSPC, "terminal helper lost errno"); }
    Require(owner.error() == EILSEQ, "later failure replaced first sticky error");
    // Even an opt-in diagnostic owner must never abort on a storage error.
    try { FailIoTerminal(EIO, "storage-is-not-invariant", &other); }
    catch (const IoShutdownError& error) { Require(error.code().value() == EIO, "storage helper lost errno"); }
    Require(other.error() == EIO, "storage error was not terminal");

    IoRetryContext retained;
    auto waiter = std::async(std::launch::async, [&] {
        try { retained.Wait(EIO, std::chrono::hours(1)); }
        catch (const IoShutdownError& error) { return error.code().value(); }
        return 0;
    });
    struct ReleaseWaiter {
        IoRetryContext& owner;
        std::future<int>& waiter;
        ~ReleaseWaiter() {
            owner.BeginClose();
            if (waiter.valid()) waiter.wait();
        }
    } release{retained, waiter};
    background_fixture::Wait([&] { return retained.retrying_requests() == 1; },
                            "terminal cause fixture did not retain the EIO retry");
    Require(!retained.error() && !retained.closing(), "retained retry became terminal before initiation");
    int initiating_error = 0;
    try { FailIoTerminal(ENOMEM, "initiating-terminal-cause", &retained); }
    catch (const IoShutdownError& error) { initiating_error = error.code().value(); }
    Require(waiter.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "terminal failure did not release retained retry");
    const int waiter_error = waiter.get();
    retained.BeginFailure(ENOSPC);
    std::cout << "terminal cause initiating=" << initiating_error
              << " retained=" << waiter_error << " sticky=" << retained.error() << '\n';
    Require(initiating_error == ENOMEM && waiter_error == ENOMEM && retained.error() == ENOMEM &&
                retained.closing() && retained.retrying_requests() == 0,
            "retained EIO or later failure replaced initiating ENOMEM");
}
void RunRead(const fs::path& path, int injected_errno, bool multi = false) {
    auto options = background_fixture::Options();
    auto log = std::make_shared<Capture>(); options.logger = log;
    std::unique_ptr<DB> db, independent;
    Seed(options, path, db);
    auto other_options = options;
    other_options.abort_on_invariant_violation = true;
    other_options.logger = std::make_shared<Capture>();
    Ok(DB::Open(other_options, path.string() + "-independent", &independent));
    ReadFault fault;
    fault.error = injected_errno;
    std::vector<uint8_t> value{'n', 'o'};
    Status status;
    {
        ShutdownTestPeer::ReadFaultWindow hold(*db, injected_errno == 0);
        if (injected_errno) {
            bool found = false;
            for (const auto& file : fs::directory_iterator(path)) {
                if (file.path().extension() != ".sst") continue;
                struct stat info{}; Require(::stat(file.path().c_str(), &info) == 0, "cannot stat committed SST");
                Require(!found, "fixture unexpectedly created multiple SSTs");
                fault.device = info.st_dev; fault.inode = info.st_ino; found = true;
            }
            Require(found, "fixture has no committed SST");
        }
        FaultScope scope(fault);
        if (multi) {
            // The first complete window succeeds from memory before the
            // following disk key finds the broken routing publication.
            const size_t count = UringRead::BatchWindow() + 1;
            std::vector<Slice> keys(count, "wal-only"); keys.back() = "seed";
            std::vector<std::vector<uint8_t>> values(count);
            std::vector<Status> statuses(count);
            status = db->MultiGet({}, keys.data(), count, values.data(), statuses.data());
            for (size_t i = 0; i < count; ++i)
                Require(statuses[i].IsCorruption() && values[i].empty(),
                        "MultiGet retained partial success after terminal failure");
            value.clear();
        } else status = db->Get({}, "seed", &value);
    } // Join the publication owner before any Close/drain, including failure.
    Require(status.IsCorruption() && value.empty(), "internal read fault was not empty Corruption");
    Require(!injected_errno || fault.calls.load() > 0, "pinned syscall fault did not fire");
    Require(ShutdownTestPeer::PinsReleased(*db), "read invariant left physical or fd pins live");
    Require(log->Contains(injected_errno ? "get-pinned-page-io" : multi ?
            "multiget-unresolved-authoritative-route" : "get-unresolved-authoritative-route"),
            "missing owner-bound invariant diagnostic");
    if (injected_errno) Require(log->Contains("errno=" + std::to_string(injected_errno)), "missing actual syscall errno");
    Require(db->Resume().IsCorruption() && db->Put({}, "refused", "x").IsCorruption(),
            "terminal invariant admitted Resume/write");
    Ok(independent->Put({}, "independent", "alive")); Ok(independent->SyncWAL()); Ok(independent->Flush());
    Require(db->Close().IsCorruption() && db->Close().IsCorruption(), "terminal Close lost Corruption");
    Require(ShutdownTestPeer::Joined(*db), "terminal Close did not join accepted owners");
    db.reset();
    Ok(DB::Open(options, path.string(), &db)); Model(*db); Ok(db->Resume()); Ok(db->Close());
    Ok(independent->Close()); independent.reset();
    Ok(DB::Open(other_options, path.string() + "-independent", &independent));
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "alive", "independent DB changed on reopen");
    Ok(independent->Close());
}
void Governor(const fs::path& path) {
    struct Events {
        std::atomic<bool> waiting{false}, armed{false}, fired{false};
        static int Hook(void* opaque, const char* site) noexcept {
            auto& events = *static_cast<Events*>(opaque);
            if (!std::strcmp(site, "background-active-admission-wait")) events.waiting.store(true);
            if (!std::strcmp(site, "trl-governor-invariant") && events.armed.load()) {
                events.fired.store(true); return EILSEQ;
            }
            return 0;
        }
    } events; // survives the worker's terminal callback and join
    std::unique_ptr<DB> db;
    Seed(background_fixture::Options(), path, db);
    ShutdownTestPeer::Context(*db).SetTestFault(&Events::Hook, &events);
    auto held = ShutdownTestPeer::HoldActive(*db);
    // A fitting point batch publishes through the active shard without taking
    // active_set_mutex_. Seal the real seeded generation while owning that
    // mutex so this batch must reach cancellable rotation admission instead.
    ShutdownTestPeer::SealActive(*db);
    const auto wal_before = ShutdownTestPeer::WalPosition(*db);
    std::future<Status> write;
    struct Release {
        decltype(held)& lock; std::future<Status>& future;
        ~Release() { if (lock.owns_lock()) lock.unlock(); if (future.valid()) future.wait(); }
    } release{held, write};
    WriteBatch batch; Ok(batch.Put("refused", "not-published"));
    write = std::async(std::launch::async, [&] { return db->Write({}, batch); });
    background_fixture::Wait([&] { return events.waiting.load(); }, "batch never reached held active admission");
    Require(write.wait_for(std::chrono::seconds(0)) != std::future_status::ready &&
                ShutdownTestPeer::WalPosition(*db) == wal_before && !events.fired.load(),
            "batch published or governor fired before held admission was established");
    events.armed.store(true);
    Require(write.wait_for(std::chrono::seconds(5)) == std::future_status::ready && write.get().IsCorruption(),
            "governor invariant did not release blocked admission with Corruption");
    background_fixture::Wait([&] { return ShutdownTestPeer::TerminalNotified(*db); },
                            "governor did not execute native terminal notification");
    Require(events.fired.load(), "actual governor failure hook did not fire");
    Require(held.owns_lock() && ShutdownTestPeer::WalPosition(*db) == wal_before,
            "governor refusal required active unlock or admitted the refused batch to WAL");
    held.unlock();
    Require(db->Flush().IsCorruption() && db->Resume().IsCorruption(), "governor failure lost permanent error");
    Require(db->Close().IsCorruption() && ShutdownTestPeer::Joined(*db), "governor failure did not join Close");
    db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Model(*db); Ok(db->Close());
}
int AbortRoute(const fs::path& path) {
    const rlimit no_core{0, 0}; (void)::setrlimit(RLIMIT_CORE, &no_core);
    auto options = background_fixture::Options(); options.abort_on_invariant_violation = true;
    std::unique_ptr<DB> db; Seed(options, path, db);
    ShutdownTestPeer::ReadFaultWindow hold(*db, true);
    std::vector<uint8_t> value;
    (void)db->Get({}, "seed", &value);
    return 91;
}
void OptIn(const fs::path& path) {
    int descriptors[2]; Require(::pipe(descriptors) == 0, "pipe failed");
    const std::string executable = fs::read_symlink("/proc/self/exe").string();
    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (child == 0) {
        ::close(descriptors[0]);
        if (::dup2(descriptors[1], STDERR_FILENO) < 0) _exit(92);
        ::close(descriptors[1]);
        ::execl(executable.c_str(), executable.c_str(), "--abort-route", path.c_str(), nullptr);
        _exit(93);
    }
    ::close(descriptors[1]);
    std::string diagnostic; char buffer[4096];
    for (;;) {
        const auto size = ::read(descriptors[0], buffer, sizeof(buffer));
        if (size < 0 && errno == EINTR) continue;
        Require(size >= 0, "child diagnostic read failed");
        if (!size) break;
        diagnostic.append(buffer, static_cast<size_t>(size));
    }
    ::close(descriptors[0]);
    int status;
    while (::waitpid(child, &status, 0) < 0) Require(errno == EINTR, "waitpid failed");
    // Preserve all child sanitizer diagnostics even on the expected abort.
    std::cerr << diagnostic;
    Require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT,
            "opt-in actual route invariant did not abort: " + diagnostic);
    Require(diagnostic.find("[get-unresolved-authoritative-route] invariant violation") != std::string::npos,
            "opt-in abort lost invariant diagnostic");
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Model(*db); Ok(db->Close());
}
}
extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t count, off_t offset) {
    if (auto* fault = read_fault.load(std::memory_order_acquire); fault && fault->error) {
        struct stat info{};
        if (::fstat(fd, &info) == 0 && info.st_dev == fault->device && info.st_ino == fault->inode) {
            fault->calls.fetch_add(1, std::memory_order_relaxed);
            errno = fault->error; return -1;
        }
    }
    return __real_pread(fd, buffer, count, offset);
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--abort-route") return AbortRoute(argv[2]);
    char pattern[] = "/tmp/axiom-invariant-policy-XXXXXX";
    const char* made = ::mkdtemp(pattern); if (!made) return 1;
    const fs::path root(made);
    try {
        Helpers();
        OptIn(root / "opt-in");
        RunRead(root / "route", 0);
        RunRead(root / "multiget", 0, true);
        RunRead(root / "fd", EBADF);
        RunRead(root / "buffer", EFAULT);
        Governor(root / "governor");
        fs::remove_all(root);
        std::cout << "PASS owner-bound invariant policy, read pin release, drain and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
