#include "axiom/db.h"
#include "database.h"
#include "db_options.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "column_family_registry.h"
#include "wal_frame.h"
#include "record_page.h"
#include "flush_io_retry.h"
#include "storage_fd_guard.h"

#include <atomic>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static void Hook(DB& db, IoRetryContext::TestFault hook, void* argument) {
        db.SetShutdownIoTestHook(hook, argument);
    }
    static void Hook(Database& db, IoRetryContext::TestFault hook, void* argument) {
        db.shutdown_io_.SetTestFault(hook, argument);
    }
    static void BeginErrorClose(Database& db) { db.shutdown_io_.BeginClose(); }
    static bool CompactionStopped(Database& db) { return db.shutdown_io_.compaction_stopped(); }
    static int TerminalError(Database& db) { return db.shutdown_io_.error(); }
    static void Fail(Database& db, int error) {
        db.shutdown_io_.BeginFailure(error);
        db.NotifyShutdownIoFailure();
    }
    static bool CompleteL0Generation(Database& db) { return db.L0GenerationReadyOnDisk(); }
    static void PauseAutomatic(Database& db, bool pause) {
        {
            std::lock_guard<std::mutex> lock(db.compacting_mutex_);
            db.manual_compaction_active_.store(pause, std::memory_order_release);
        }
        db.compaction_cv_.notify_all();
    }
    static bool HealthyJoined(Database& db) {
        return db.shutdown_io_.error() == 0 && db.trl_map_ &&
            db.compaction_executor_->route_pipeline()->pending_tasks() == 0 &&
            db.in_flight_compactions_.load() == 0 && db.active_compaction_work_.load() == 0 &&
            db.shutdown_io_.retrying_requests() == 0 &&
            (!db.terminal_compaction_memory_.empty() ||
             db.compaction_executor_->route_pipeline()->GetRouteMemoryStats().map_debt_reserved_live_bytes == 0);
    }
    static void Quiesce(Database& db) {
        std::unique_lock<std::mutex> lock(db.compaction_cv_mutex_);
        db.compaction_cv_.wait(lock, [&] { return db.CompactionQuiescent(); });
    }
    static Status CompactDurableFragments(Database& db) {
        // Fixture-only explicit ownership of the existing ordinary tier
        // path. Public CompactRange deliberately uses streaming rewrites.
        {
            std::lock_guard<std::mutex> lock(db.compacting_mutex_);
            db.manual_compaction_active_.store(true, std::memory_order_release);
        }
        struct Release {
            Database& db;
            ~Release() { db.manual_compaction_active_.store(false, std::memory_order_release); }
        } release{db};
        try {
            {
                std::unique_lock<std::mutex> lock(db.compaction_cv_mutex_);
                db.compaction_cv_.wait(lock, [&] { return db.in_flight_compactions_.load() == 0; });
            }
            for (size_t tier = db.bucket_id_allocator_->NumTiers() - 2; tier != 0; --tier) {
                while (!db.bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(tier)).empty())
                    if (!db.TryCompactOneTier(static_cast<int>(tier), false)) return Status::Busy("fixture tier claim failed");
            }
            return {};
        } catch (const std::system_error& error) { return Status::FromError(error.code()); }
          catch (const axiom::CompactionStopped&) { return Status::ShutdownInProgress("terminal compaction stop"); }
    }
    static std::future<Status> LaunchJoinedCompaction(Database& db, bool durable_fragments) {
        // A fixture task in the database's joined worker ownership, rather
        // than an external caller which must join itself before destruction.
        auto completion = std::make_shared<std::promise<Status>>();
        auto future = completion->get_future();
        db.compaction_threads_.emplace_back([&db, durable_fragments, completion] {
            try {
                completion->set_value(durable_fragments ? CompactDurableFragments(db) : db.CompactRange());
            } catch (...) { completion->set_exception(std::current_exception()); }
        });
        return future;
    }
    static bool JoinedBeforeRoutingRetirement(Database& db) {
        if (!db.trl_map_ || db.in_flight_compactions_.load() != 0 ||
            db.active_compaction_work_.load() != 0 || db.in_flight_flushes_.load() != 0 ||
            db.compaction_executor_->route_pipeline()->pending_tasks() != 0 ||
            db.shutdown_io_.retrying_requests() != 0) return false;
        for (const auto& worker : db.compaction_threads_) if (worker.joinable()) return false;
        for (const auto& worker : db.flush_threads_) if (worker.joinable()) return false;
        if (db.wal_drain_thread_.joinable() || db.wal_sync_thread_.joinable() ||
            db.wal_retire_thread_.joinable()) return false;
        return true;
    }
    static bool FinalRoutingDrainAfterObservers(Database& db) {
        // Exercise the exact destruction helper only after fixture observers
        // have joined. Production calls this from Database's destructor.
        if (!JoinedBeforeRoutingRetirement(db)) return false;
        db.RetireTerminalRouting();
        const auto memory = db.compaction_executor_->route_pipeline()->GetRouteMemoryStats();
        return db.terminal_compaction_memory_.empty() && !db.trl_map_ &&
            memory.scratch_reserved_live_bytes == 0 && memory.map_debt_reserved_live_bytes == 0 &&
            memory.map_transient_reserved_live_bytes == 0 && db.shutdown_io_.retrying_requests() == 0;
    }
};
}

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
struct Fault {
    std::atomic<bool> enabled{true};
    std::atomic<uint64_t> fired{0};
    std::atomic<uint64_t> sites_seen{0};
    const char* site = "async-pwrite";
    int error = ENOSPC;
    bool after_fragment = false;
    const char* boundary = "compaction-stream-frontier-published";
    std::atomic<uint64_t> retired_prefixes{0};
    axiom::Database* healthy_database = nullptr;
    static int Refuse(void* argument, const char* site) {
        auto& fault = *static_cast<Fault*>(argument);
        if (fault.sites_seen.fetch_add(1, std::memory_order_relaxed) < 8)
            std::fprintf(stderr, "[io-close-fixture-site] %s\n", site);
        if (std::strcmp(site, fault.boundary) == 0) {
            fault.retired_prefixes.fetch_add(1, std::memory_order_release);
            if (fault.healthy_database != nullptr) {
                fault.fired.fetch_add(1, std::memory_order_release);
                while (fault.enabled.load(std::memory_order_acquire) &&
                       !axiom::ShutdownTestPeer::CompactionStopped(*fault.healthy_database) &&
                       axiom::ShutdownTestPeer::TerminalError(*fault.healthy_database) == 0)
                    std::this_thread::yield();
            }
            return 0;
        }
        if (fault.healthy_database != nullptr) return 0;
        if (!fault.enabled.load(std::memory_order_acquire) || std::strcmp(site, fault.site) != 0)
            return 0;
        if (fault.after_fragment && fault.retired_prefixes.load(std::memory_order_acquire) == 0) return 0;
        fault.fired.fetch_add(1, std::memory_order_release);
        return fault.error;
    }
};
struct RecoverOnExit {
    Fault& fault;
    ~RecoverOnExit() { fault.enabled.store(false, std::memory_order_release); }
};

class MemoryObserver {
public:
    explicit MemoryObserver(axiom::Database& db) : worker_([this, &db] {
        while (!stop_.load(std::memory_order_acquire)) {
            const auto* map = db.GetTRLMap();
            if (map) { (void)map->GetMemoryBreakdown(); ++observations_; }
        }
    }) {}
    ~MemoryObserver() { Stop(); }
    uint64_t Stop() {
        stop_.store(true, std::memory_order_release);
        if (worker_.joinable()) worker_.join();
        return observations_.load();
    }
private:
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> observations_{0};
    std::thread worker_;
};

axiom::Options FixtureOptions() {
    // Established small public-API correctness geometry, not a benchmark.
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10;
    options.flush_threads = 2;
    options.compaction_threads = 2;
    options.k_l0 = 2;
    options.k_general = 2;
    options.routing_bits = 12;
    return options; // WAL ON: close must retain every unpublished record.
}

using WalImage = std::map<std::string, std::vector<uint8_t>>;
WalImage ReadWals(const std::filesystem::path& directory) {
    WalImage image;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().extension() != ".wal") continue;
        std::ifstream input(entry.path(), std::ios::binary);
        Require(input.good(), "cannot inspect retained WAL");
        image[entry.path().filename().string()] = {
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
    return image;
}
std::map<std::string, std::string> WalRecords(const std::filesystem::path& directory,
                                           const WalImage& image, size_t maximum_payload) {
    std::map<std::string, std::string> records;
    class Collect final : public axiom::WriteBatch::Handler {
    public:
        explicit Collect(std::map<std::string, std::string>& output) : output_(output) {}
        axiom::Status Record(axiom::WriteBatch::Type type, uint32_t family,
                             axiom::Slice key, axiom::Slice value) override {
            Require(type == axiom::WriteBatch::Type::kPut && family == 0,
                    "unexpected fixture WAL operation");
            const auto prefix = axiom::ColumnFamilyRegistry::Prefix(0);
            const auto encoded = key.ToString();
            Require(encoded.compare(0, prefix.size(), prefix) == 0, "WAL lost family prefix");
            output_[encoded.substr(prefix.size())] = value.ToString();
            return {};
        }
    private:
        std::map<std::string, std::string>& output_;
    } collect(records);
    for (const auto& [path, bytes] : image) {
        if (bytes.empty()) continue;
        const auto result = axiom::wal_frame::Read((directory / path).string(), maximum_payload,
            [&](uint64_t, const axiom::WriteBatch& batch) { Ok(batch.Iterate(collect)); });
        Require(!result.incomplete_tail && result.valid_bytes == bytes.size(),
                "closed WAL has an incomplete frame");
    }
    Require(ReadWals(directory) == image, "WAL inspection changed retained bytes");
    return records;
}

void CheckAll(axiom::DB& db, const std::map<std::string, std::string>& expected) {
    for (const auto& [key, value] : expected) {
        std::vector<uint8_t> found;
        Ok(db.Get({}, key, &found));
        Require(std::string(found.begin(), found.end()) == value, "reopen changed an accepted value");
    }
    auto iterator = db.NewIterator();
    iterator->SeekToFirst();
    for (const auto& [key, value] : expected) {
        Require(iterator->Valid() && iterator->key().ToString() == key &&
                iterator->value().ToString() == value, "reopened scan differs from accepted model");
        iterator->Next();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "reopened scan has unexpected records");
}

void CheckFlushFailure(const std::filesystem::path& root) {
    Fault fault;
    std::unique_ptr<axiom::DB> failing, independent;
    const auto options = FixtureOptions();
    Ok(axiom::DB::Open(options, (root / "failing").string(), &failing));
    Ok(axiom::DB::Open(options, (root / "independent").string(), &independent));
    RecoverOnExit recovery{fault};
    std::map<std::string, std::string> accepted;
    for (size_t i = 0; i < 64; ++i) {
        const std::string key = "baseline/" + std::to_string(i);
        accepted[key] = std::string(128, static_cast<char>('a' + i % 20));
        Ok(failing->Put({}, key, accepted[key]));
    }
    Ok(failing->Flush());
    axiom::ShutdownTestPeer::Hook(*failing, &Fault::Refuse, &fault);
    // Rotate one ordinary active set into a background flush. Do not call
    // public Flush concurrently with Close: that foreground API deliberately
    // retains family ownership through its durability boundary.
    for (size_t i = 0; i < 16384 && fault.fired.load(std::memory_order_acquire) == 0; ++i) {
        const std::string key = "pending/" + std::to_string(i);
        const std::string value(128, static_cast<char>('A' + i % 20));
        const auto status = failing->Put({}, key, value);
        if (!status.ok()) {
            Require(status.IsIOError() && fault.fired.load(std::memory_order_acquire) != 0,
                    "background writer failed before the injected refusal");
            break; // The recoverable latch rejects only this unaccepted write.
        }
        accepted[key] = value;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (fault.fired.load(std::memory_order_acquire) == 0 &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(fault.fired.load(std::memory_order_acquire) != 0, "background refusal was not exercised");
    Ok(independent->Put({}, "independent", "before-close"));
    Ok(independent->Flush());
    auto survivor = failing->NewIterator();
    survivor->SeekToFirst();
    Require(survivor->Valid(), "failed flush removed the readable source image");
    const auto snapshot = failing->GetSnapshot();
    const auto started = std::chrono::steady_clock::now();
    const auto error = failing->Close();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    Require(error.code() == axiom::Status::Code::kIOError, "refused close reported successful durability");
    Require(failing->Close().ToString() == error.ToString(), "repeated close hid the first error");
    Require(seconds < 5, "failed close did not promptly drain");
    std::vector<uint8_t> value;
    Require(failing->Get({}, "baseline/0", &value).code() == axiom::Status::Code::kShutdownInProgress,
            "failed terminal close admitted reads");
    Require(failing->Put({}, "after-close", "invalid").code() == axiom::Status::Code::kShutdownInProgress,
            "failed terminal close admitted writes");
    survivor->Next();
    Require(!survivor->Valid() && survivor->status().code() == axiom::Status::Code::kShutdownInProgress,
            "surviving iterator accessed retired routing");
    survivor.reset();
    Ok(independent->Put({}, "independent", "after-close"));
    Ok(independent->Flush());
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "after-close", "another database inherited the failure");
    Ok(independent->Close());
    independent.reset();
    failing.reset();
    fault.enabled.store(false, std::memory_order_release);
    const auto before = ReadWals(root / "failing");
    const auto records = WalRecords(root / "failing", before, options.memory_budget_bytes);
    size_t unpublished = 0;
    for (const auto& [key, expected] : accepted) {
        if (key.compare(0, 8, "pending/") != 0) continue;
        const auto found = records.find(key);
        Require(found != records.end() && found->second == expected,
                "failed close discarded an accepted unpublished WAL record");
        ++unpublished;
    }
    Require(unpublished != 0, "fixture never accepted an unpublished write");
    // Each open starts from an independent copy of the failed-close image.
    // WAL-off affects future writes, not recovery of already accepted records.
    for (bool disable_wal : {false, true}) {
        auto reopen_options = options;
        reopen_options.disable_wal = disable_wal;
        const auto recovered = root / (disable_wal ? "recovery-nowal" : "recovery-wal");
        std::filesystem::copy(root / "failing", recovered, std::filesystem::copy_options::recursive);
        for (unsigned open = 0; open != 2; ++open) {
            std::unique_ptr<axiom::DB> reopened;
            Ok(axiom::DB::Open(reopen_options, recovered.string(), &reopened));
            CheckAll(*reopened, accepted);
            Ok(reopened->Close());
        }
        Require(ReadWals(root / "failing") == before, "recovery changed the original WAL image");
    }
    std::unique_ptr<axiom::DB> reopened;
    Ok(axiom::DB::Open(options, (root / "independent").string(), &reopened));
    CheckAll(*reopened, {{"independent", "after-close"}});
    Ok(reopened->Close());
    std::cout << "terminal flush error: " << unpublished
              << " accepted unpublished records retained and recovered, close=" << seconds << "s PASS\n";
}

// Simulate a consumed writeback error by destroying the already-accepted
// buffered prefix before reporting EIO. A suffix-only or barrier-only retry
// would return success with the wrong file contents.
void CheckBufferedMetadataRewrite(const std::filesystem::path& root, bool sync_failure) {
    std::filesystem::create_directories(root);
    const std::string path = (root / "retained-metadata").string();
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    Require(fd >= 0, "cannot create buffered rewrite fixture");
    axiom::detail::StorageFdGuard owner(fd);
    std::vector<uint8_t> bytes(8192);
    for (size_t i = 0; i != bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i * 17 + i / 13);
    const size_t prefix = sync_failure ? bytes.size() : bytes.size() / 2;
    Require(::write(fd, bytes.data(), prefix) == static_cast<ssize_t>(prefix),
            "cannot prepare accepted metadata prefix");
    struct LostWriteback {
        int* descriptor;
        const char* site;
        size_t prefix;
        unsigned fired = 0;
        bool clobbered = false;
        static int Refuse(void* argument, const char* site) {
            auto& self = *static_cast<LostWriteback*>(argument);
            if (std::strcmp(site, self.site) != 0 || self.fired != 0) return 0;
            ++self.fired;
            std::array<uint8_t, 8192> lost{};
            self.clobbered = ::pwrite(*self.descriptor, lost.data(), self.prefix, 0) ==
                static_cast<ssize_t>(self.prefix);
            return EIO;
        }
    } fault{&fd, sync_failure ? "fixture-metadata-fsync" : "fixture-metadata-write", prefix};
    axiom::IoRetryContext context;
    context.SetTestFault(&LostWriteback::Refuse, &fault);
    axiom::IoRetryJob job(context);
    axiom::IoRetryScope retry_scope(&context, &job);
    const auto rewrite = [&](int descriptor) {
        axiom::detail::WriteFlushBytes(descriptor, bytes.data(), bytes.size(),
                                       "fixture-metadata-write");
    };
    if (!sync_failure) {
        axiom::detail::AppendFlushBuffered(fd, path, [&](int descriptor) {
            axiom::detail::WriteFlushBytes(descriptor, bytes.data() + prefix,
                bytes.size() - prefix, "fixture-metadata-write");
        }, rewrite);
    }
    axiom::detail::SyncFlushBuffered(fd, path, "fixture-metadata-fsync", rewrite);
    Require(fault.fired == 1 && fault.clobbered && context.background_error() == EIO &&
            context.failed_background_jobs() == 1 && context.retrying_requests() == 0 &&
            context.Resume() == axiom::IoRetryContext::ResumeResult::kBusy,
            "metadata retry lost its failed owner after the syscall recovered");
    std::ifstream input(path, std::ios::binary);
    const std::vector<uint8_t> actual{std::istreambuf_iterator<char>(input),
                                      std::istreambuf_iterator<char>()};
    Require(actual == bytes, "metadata retry falsely accepted lost buffered prefix bytes");
    job.Complete();
    Require(context.Resume() == axiom::IoRetryContext::ResumeResult::kReady &&
            context.background_error() == 0,
            "completed metadata owner did not permit explicit Resume");
    std::cout << "PASS buffered metadata " << (sync_failure ? "fsync" : "write")
              << " failure reconstructs the complete retained image before Resume\n";
}

// A successful retry of a failed fsync does not prove discarded inode or
// namespace writeback survived. Keep this failure terminal even after the
// injected refusal is removed; the complete accepted model comes from WAL.
void CheckDurabilityFailure(const std::filesystem::path& root, const char* site) {
    const auto options = FixtureOptions();
    Fault fault; fault.site = site; fault.error = EIO;
    RecoverOnExit recovery{fault};
    std::map<std::string, std::string> accepted;
    std::unique_ptr<axiom::DB> database;
    Ok(axiom::DB::Open(options, root.string(), &database));
    for (size_t round = 0; round != 2; ++round) {
        for (size_t i = 0; i != 64; ++i) {
            const std::string key = std::string(round ? "pending/" : "baseline/") + std::to_string(i);
            const std::string value(128, static_cast<char>('a' + i % 20));
            Ok(database->Put({}, key, value));
            accepted[key] = value;
        }
        if (round == 0) Ok(database->Flush());
    }
    Ok(database->SyncWAL());
    WalImage sources;
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        if (entry.path().extension() != ".sst") continue;
        std::ifstream input(entry.path(), std::ios::binary);
        Require(bool(input), "cannot capture durable SST source");
        sources[entry.path().filename().string()] = {
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
    Require(!sources.empty(), "barrier fixture has no durable source SST");
    axiom::ShutdownTestPeer::Hook(*database, &Fault::Refuse, &fault);
    auto flush = std::async(std::launch::async, [&] { return database->Flush(); });
    const bool drained = flush.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!drained) database->BeginShutdown();
    const auto flushed = flush.get();
    Require(drained && flushed.IsIOError() && fault.fired.load() == 1,
            "uncertain barrier was retried, hung, or falsely reported durable");
    fault.enabled.store(false, std::memory_order_release);
    uint64_t terminal = 0;
    Require(database->GetIntProperty("axiom.terminal-io-error", &terminal) && terminal == EIO,
            "uncertain durability did not retain the terminal error");
    Require(database->Resume().IsIOError() && database->Resume().IsIOError(),
            "Resume cleared an uncertain durability barrier");
    Require(database->Put({}, "after-failure", "must-not-publish").IsIOError(),
            "uncertain durability admitted a new write");
    const auto started = std::chrono::steady_clock::now();
    const auto closed = database->Close();
    Require(closed.IsIOError() && database->Close().ToString() == closed.ToString() &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() < 5,
            "uncertain barrier Close lost its error or did not drain");
    database.reset();
    for (const auto& [name, expected] : sources) {
        std::ifstream input(root / name, std::ios::binary);
        Require(bool(input), "uncertain barrier deleted a durable SST source");
        const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                                       std::istreambuf_iterator<char>()};
        Require(bytes == expected, "uncertain barrier changed a durable SST source");
    }
    const auto wals = ReadWals(root);
    const auto records = WalRecords(root, wals, options.memory_budget_bytes);
    for (const auto& [key, value] : accepted) {
        if (key.compare(0, 8, "pending/") != 0) continue;
        const auto found = records.find(key);
        Require(found != records.end() && found->second == value,
                "uncertain flush retired an accepted unpublished WAL record");
    }
    Ok(axiom::DB::Open(options, root.string(), &database));
    CheckAll(*database, accepted);
    Ok(database->Put({}, "after-reopen", "writable"));
    Ok(database->Close());
    std::cout << "PASS " << site << " requires reopen; Resume refused; Close drained; full model recovered\n";
}


void CheckForegroundFlush(const std::filesystem::path& root, bool split_shutdown = false) {
    Fault fault;
    std::unique_ptr<axiom::DB> database;
    Ok(axiom::DB::Open(FixtureOptions(), root.string(), &database));
    RecoverOnExit recovery{fault};
    Ok(database->Put({}, "foreground", "accepted"));
    axiom::ShutdownTestPeer::Hook(*database, &Fault::Refuse, &fault);
    auto flush = std::async(std::launch::async, [&] { return database->Flush(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (fault.fired.load(std::memory_order_acquire) == 0 &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    if (fault.fired.load(std::memory_order_acquire) == 0)
        fault.enabled.store(false, std::memory_order_release);
    Require(fault.fired.load(std::memory_order_acquire) != 0, "foreground flush did not reach refused I/O");
    auto writer = std::async(std::launch::async, [&] {
        // A new writer must observe the background latch before Close.
        // This ceiling also catches missing admission checks without changing
        // any engine capacity.
        const size_t limit = FixtureOptions().memory_budget_bytes / 128u;
        for (size_t i = 0; i < limit; ++i) {
            const auto status = database->Put({}, "blocked/" + std::to_string(i), std::string(128, 'x'));
            if (!status.ok()) return status;
        }
        return axiom::Status::OK();
    });
    const bool writer_rejected_before_close =
        writer.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    bool drained_before_close = true;
    bool rejected_after_begin = true;
    if (split_shutdown) {
        // The server cannot join handlers blocked in native I/O before
        // announcing terminal shutdown. BeginShutdown must release these
        // callers without starting the physical Close/retirement phase.
        database->BeginShutdown();
        database->BeginShutdown();
        rejected_after_begin = database->Put({}, "after-begin", "must-not-publish").code() ==
            axiom::Status::Code::kShutdownInProgress;
        const auto drain_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const bool flush_drained = flush.wait_until(drain_deadline) == std::future_status::ready;
        const bool writer_drained = writer.wait_until(drain_deadline) == std::future_status::ready;
        drained_before_close = flush_drained && writer_drained;
        if (!drained_before_close) fault.enabled.store(false, std::memory_order_release);
    }
    auto close = std::async(std::launch::async, [&] { return database->Close(); });
    const bool drained = close.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!drained) fault.enabled.store(false, std::memory_order_release);
    const auto flush_status = flush.get(), writer_status = writer.get(), close_status = close.get();
    std::cerr << "[io-close-foreground] split=" << split_shutdown << " drained-before-close=" << drained_before_close
              << " drained=" << drained << " flush=" << flush_status.ToString()
              << " writer=" << writer_status.ToString() << " close=" << close_status.ToString() << '\n';
    Require(writer_rejected_before_close && writer_status.IsIOError(),
            "new writer did not reject the held background error before Close");
    // A loop iteration admitted before close propagates the storage error;
    // one reaching Ready after the close request is rejected as shutdown.
    const bool writer_rejected = writer_status.IsIOError() ||
        writer_status.code() == axiom::Status::Code::kShutdownInProgress;
    Require(drained && flush_status.IsIOError() && writer_rejected && close_status.IsIOError(),
            "terminal close did not release foreground flush/write ownership with its I/O error");
    Require(drained_before_close && rejected_after_begin,
            "BeginShutdown did not release refused native calls and reject new writes before Close");
    Require(database->Close().ToString() == close_status.ToString(), "split shutdown lost its terminal error");
    std::cout << "foreground Flush drains and new Put rejects before terminal retirement PASS\n";
}

void CheckCoverageFailure(const std::filesystem::path& root) {
    Fault fault;
    fault.site = "wal-flush-coverage";
    std::unique_ptr<axiom::DB> database;
    Ok(axiom::DB::Open(FixtureOptions(), root.string(), &database));
    RecoverOnExit recovery{fault};
    Ok(database->Put({}, "coverage", "accepted"));
    axiom::ShutdownTestPeer::Hook(*database, &Fault::Refuse, &fault);
    auto flush = std::async(std::launch::async, [&] { return database->Flush(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (fault.fired.load(std::memory_order_acquire) == 0 &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const bool refused = fault.fired.load(std::memory_order_acquire) != 0;
    if (!refused) fault.enabled.store(false, std::memory_order_release);
    Require(refused, "coverage publication did not reach refused I/O");
    const bool waiting = flush.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout;
    auto close = std::async(std::launch::async, [&] { return database->Close(); });
    const bool drained = close.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!drained) fault.enabled.store(false, std::memory_order_release);
    const auto flush_status = flush.get(), close_status = close.get();
    std::cerr << "[io-close-coverage] waiting=" << waiting << " drained=" << drained
              << " flush=" << flush_status.ToString() << " close=" << close_status.ToString() << '\n';
    // Automatic coverage can encounter the refusal before ForceFlush reaches
    // its own proof. That first error poisons the WAL, so ForceFlush must
    // return it promptly rather than entering another publication retry.
    // If foreground publication reaches the hook first, Close still has to
    // wake that retry before acquiring the exclusive family lease. Both paths
    // must drain and preserve the exact original failure.
    const auto expected = axiom::Status::FromError(
        std::error_code(ENOSPC, std::system_category())).ToString();
    Require(drained && flush_status.ToString() == expected && close_status.ToString() == expected,
            "coverage refusal did not drain with the original ENOSPC on Flush and Close");
    Require(database->Close().ToString() == close_status.ToString(),
            "repeated close lost the coverage publication error");
    std::cout << "WAL coverage " << (waiting ? "retry wake" : "sticky prompt return")
              << " preserves terminal I/O error and drains PASS\n";
}

std::string CompactKey(size_t number) {
    std::string key(sizeof(uint64_t), '\0');
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - 1 - i] = static_cast<char>(number);
        number >>= 8;
    }
    return key;
}
std::string CompactValue(size_t number) {
    return number % 17 == 0 ? std::string{} : std::string(128, static_cast<char>(number % 251));
}
void CheckMissingCompactionSst(const std::filesystem::path& root, const char* site) {
    axiom::DatabaseConfig config;
    Ok(axiom::BuildPublicDatabaseConfig(FixtureOptions(), root.string(), &config));
    const auto key = [](size_t number) { return axiom::ColumnFamilyRegistry::Prefix(0) + CompactKey(number); };
    constexpr size_t count = 128;
    Fault fault; fault.site = site; fault.error = ENOENT;
    {
        axiom::Database database(config);
        struct Pause {
            axiom::Database& database;
            bool active = true;
            explicit Pause(axiom::Database& db) : database(db) {
                axiom::ShutdownTestPeer::PauseAutomatic(database, true);
                axiom::ShutdownTestPeer::Quiesce(database);
            }
            void Release() {
                if (active) { active = false; axiom::ShutdownTestPeer::PauseAutomatic(database, false); }
            }
            ~Pause() { Release(); }
        } pause(database);
        RecoverOnExit recovery{fault};
        // Two ordinary small flushes fill this existing k_l0=2 fixture's
        // generation. Only automatic admission is held; no engine settings,
        // files, or source visibility are changed to manufacture the failure.
        for (size_t round = 0; round != 2; ++round) {
            for (size_t i = round * count / 2; i != (round + 1) * count / 2; ++i) {
                Ok(database.Put({}, key(i), CompactValue(i)));
                if (i % 31 == 0) Ok(database.Delete({}, key(i)));
            }
            database.ForceFlush();
        }
        Require(axiom::ShutdownTestPeer::CompleteL0Generation(database),
                "missing-SST fixture did not establish an automatic compaction cohort");
        WalImage sources;
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            if (entry.path().extension() != ".sst") continue;
            std::ifstream input(entry.path(), std::ios::binary);
            Require(input.good(), "cannot retain missing-SST source image");
            sources[entry.path().filename().string()] = {
                std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        }
        Require(!sources.empty(), "missing-SST fixture has no durable source files");
        axiom::ShutdownTestPeer::Hook(database, &Fault::Refuse, &fault);
        pause.Release(); // the real CompactionWorkerThread owns the failed Open
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (axiom::ShutdownTestPeer::TerminalError(database) == 0 &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const int terminal = axiom::ShutdownTestPeer::TerminalError(database);
        Require(fault.fired.load(std::memory_order_acquire) != 0 && terminal == EILSEQ &&
                axiom::Status::FromError(std::error_code(terminal, std::system_category())).IsCorruption(),
                "background missing-SST open did not establish terminal Corruption without external close");
        const auto started = std::chrono::steady_clock::now();
        axiom::Status closed;
        try { database.Shutdown(); }
        catch (const std::system_error& error) { closed = axiom::Status::FromError(error.code()); }
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cerr << "[missing-sst-background] site=" << site << " refusals=" << fault.fired.load()
                  << " terminal=" << terminal << " close=" << closed.ToString() << " seconds=" << elapsed << '\n';
        Require(closed.IsCorruption() && elapsed < 5 &&
                axiom::ShutdownTestPeer::JoinedBeforeRoutingRetirement(database),
                "background missing-SST close lost corruption or failed to join native owners");
        axiom::Status repeated;
        try { database.Shutdown(); }
        catch (const std::system_error& error) { repeated = axiom::Status::FromError(error.code()); }
        Require(repeated.ToString() == closed.ToString(), "repeated missing-SST close changed its first error");
        for (const auto& [name, expected] : sources) {
            std::ifstream input(root / name, std::ios::binary);
            Require(input.good(), "failed compaction removed a recoverable source SST");
            const std::vector<uint8_t> observed{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            Require(observed == expected, "failed compaction changed a recoverable source SST");
        }
        Require(axiom::ShutdownTestPeer::FinalRoutingDrainAfterObservers(database),
                "missing-SST terminal retirement retained routing/workspace ownership");
    }
    fault.enabled.store(false, std::memory_order_release);
    {
        axiom::Database database(config);
        auto iterator = database.NewIterator(); iterator->SeekToFirst();
        for (size_t i = 0; i != count; ++i) {
            std::vector<uint8_t> found;
            const auto status = database.Get({}, key(i), &found);
            if (i % 31 == 0) { Require(status.IsNotFound(), "missing-SST recovery resurrected a deletion"); continue; }
            Ok(status);
            Require(std::string(found.begin(), found.end()) == CompactValue(i) && iterator->Valid() &&
                    iterator->key().ToString() == key(i) && iterator->value().ToString() == CompactValue(i),
                    "missing-SST recovery lost or changed a durable source record");
            iterator->Next();
        }
        Require(!iterator->Valid() && iterator->status().ok(), "missing-SST recovery has extra source records");
        iterator.reset();
        Ok(database.Put({}, key(count), "after-recovery"));
        database.Shutdown();
    }
    std::cout << "background " << site << " ENOENT becomes Corruption; sources preserved, owners joined and model recovered PASS\n";
}
void CheckTruncatedCompactionSst(const std::filesystem::path& root) {
    // Uses only the already-established fixture/native API, so this same
    // source can demonstrate the failure against the prior core archives.
    axiom::DatabaseConfig config;
    Ok(axiom::BuildPublicDatabaseConfig(FixtureOptions(), root.string(), &config));
    const auto key = [](size_t number) { return axiom::ColumnFamilyRegistry::Prefix(0) + CompactKey(number); };
    constexpr size_t count = 128;
    Fault observed;
    observed.site = "no-injected-transport-failure";
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        Require(bool(input), "cannot retain physical truncation source");
        return std::vector<uint8_t>{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    };
    const auto write = [](const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        output.close(); Require(bool(output), "cannot restore physical truncation source");
    };
    {
        axiom::Database database(config);
        struct Pause {
            axiom::Database& database;
            bool active = true;
            explicit Pause(axiom::Database& db) : database(db) {
                axiom::ShutdownTestPeer::PauseAutomatic(database, true);
                axiom::ShutdownTestPeer::Quiesce(database);
            }
            void Release() {
                if (active) { active = false; axiom::ShutdownTestPeer::PauseAutomatic(database, false); }
            }
            ~Pause() { Release(); }
        } pause(database);
        for (size_t round = 0; round != 2; ++round) {
            for (size_t i = round * count / 2; i != (round + 1) * count / 2; ++i) {
                Ok(database.Put({}, key(i), CompactValue(i)));
                if (i % 31 == 0) Ok(database.Delete({}, key(i)));
            }
            database.ForceFlush();
        }
        Require(axiom::ShutdownTestPeer::CompleteL0Generation(database),
                "truncated-SST fixture did not establish an automatic compaction cohort");
        WalImage sources, authority;
        std::filesystem::path damaged_path;
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            const auto name = entry.path().filename().string(), extension = entry.path().extension().string();
            if (extension == ".sst") {
                sources[name] = read(entry.path());
                if (damaged_path.empty() && sources[name].size() > axiom::kRecordPageBytes)
                    damaged_path = entry.path();
            } else if (extension == ".rmeta" || extension == ".trl" || extension == ".rmanifest" ||
                       extension == ".bmeta" || extension == ".vpmeta" || extension == ".csmeta") {
                authority[name] = read(entry.path());
            }
        }
        Require(!damaged_path.empty() && !authority.empty(), "truncated-SST fixture lacks source pages or authority");
        const auto original = sources.at(damaged_path.filename().string());
        Require(original.size() % axiom::kRecordPageBytes == 0, "fixture SST is not page aligned");
        const std::vector<uint8_t> damaged(original.begin(), original.end() - axiom::kRecordPageBytes);
        for (size_t offset = 0; offset < damaged.size(); offset += axiom::kRecordPageBytes)
            Require(axiom::VerifyRecordPage(damaged.data() + offset, axiom::kChecksummedPageFormat),
                    "fixture retained page checksum is invalid");
        write(damaged_path, damaged);
        RecoverOnExit recovery{observed};
        axiom::ShutdownTestPeer::Hook(database, &Fault::Refuse, &observed);
        pause.Release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (axiom::ShutdownTestPeer::TerminalError(database) == 0 &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const int terminal = axiom::ShutdownTestPeer::TerminalError(database);
        if (terminal != EILSEQ) {
            // The causal negative must stop and join real workers before it
            // reports missing detection; no fixture-owned thread can escape.
            database.BeginShutdown();
            try { database.Shutdown(); } catch (const std::system_error&) {}
            for (const auto& [name, bytes] : sources) write(root / name, bytes);
            throw std::runtime_error("FAIL missing committed SST extent detection before compaction retirement");
        }
        const auto started = std::chrono::steady_clock::now();
        axiom::Status closed;
        try { database.Shutdown(); }
        catch (const std::system_error& error) { closed = axiom::Status::FromError(error.code()); }
        Require(closed.IsCorruption() &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() < 5 &&
                axiom::ShutdownTestPeer::JoinedBeforeRoutingRetirement(database),
                "truncated-SST close lost Corruption or retained workers/borrowed owners");
        Require(observed.retired_prefixes.load() == 0, "truncated input published a compaction retirement frontier");
        for (const auto& [name, bytes] : sources)
            Require(read(root / name) == (name == damaged_path.filename().string() ? damaged : bytes),
                    "failed compaction removed or changed authoritative source SST");
        for (const auto& [name, bytes] : authority)
            Require(read(root / name) == bytes, "failed compaction retired source routing metadata");
        write(damaged_path, original);
        Require(axiom::ShutdownTestPeer::FinalRoutingDrainAfterObservers(database),
                "truncated-SST close retained terminal route or workspace ownership");
    }
    {
        axiom::Database database(config);
        auto iterator = database.NewIterator(); iterator->SeekToFirst();
        for (size_t i = 0; i != count; ++i) {
            std::vector<uint8_t> found;
            const auto status = database.Get({}, key(i), &found);
            if (i % 31 == 0) { Require(status.IsNotFound(), "repair resurrected a deletion"); continue; }
            Ok(status);
            Require(std::string(found.begin(), found.end()) == CompactValue(i) && iterator->Valid() &&
                    iterator->key().ToString() == key(i) && iterator->value().ToString() == CompactValue(i),
                    "whole-page repair/reopen lost the complete model");
            iterator->Next();
        }
        Require(!iterator->Valid() && iterator->status().ok(), "whole-page repair/reopen has extra records");
        iterator.reset(); Ok(database.Put({}, key(count), "after-recovery")); database.Shutdown();
    }
    std::cout << "PASS whole-page SST truncation detected before retirement; Close drained; repaired full model reopened\n";
}
void CheckEpochAdmissionStop(const std::filesystem::path& root, bool terminal_error) {
    // Reuse the existing WAL-on correctness geometry without changing any
    // capacity. Hold the real producer after its accepted journal writes have
    // joined and before it can schedule a route mutation or retirement.
    axiom::DatabaseConfig config;
    Ok(axiom::BuildPublicDatabaseConfig(FixtureOptions(), root.string(), &config));
    const auto key = [](size_t n) { return axiom::ColumnFamilyRegistry::Prefix(0) + CompactKey(n); };
    constexpr size_t count = 128;
    Fault fault;
    fault.boundary = "compaction-epoch-before-route-admission";
    {
        axiom::Database database(config);
        RecoverOnExit recovery{fault};
        axiom::ShutdownTestPeer::PauseAutomatic(database, true);
        axiom::ShutdownTestPeer::Quiesce(database);
        for (size_t round = 0; round != 2; ++round) {
            for (size_t i = round * count / 2; i != (round + 1) * count / 2; ++i) {
                Ok(database.Put({}, key(i), CompactValue(i)));
                if (i % 31 == 0) Ok(database.Delete({}, key(i)));
            }
            database.ForceFlush();
        }
        Require(axiom::ShutdownTestPeer::CompleteL0Generation(database),
                "epoch stop fixture lacks a complete durable cohort");
        fault.healthy_database = &database;
        axiom::ShutdownTestPeer::Hook(database, &Fault::Refuse, &fault);
        axiom::ShutdownTestPeer::PauseAutomatic(database, false);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (fault.fired.load(std::memory_order_acquire) == 0 &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const bool held = fault.fired.load(std::memory_order_acquire) != 0;
        if (!held) fault.enabled.store(false, std::memory_order_release);
        if (terminal_error) axiom::ShutdownTestPeer::Fail(database, ENOSPC);
        const auto close = [&] {
            try { database.Shutdown(); return axiom::Status::OK(); }
            catch (const std::system_error& error) { return axiom::Status::FromError(error.code()); }
        };
        const auto started = std::chrono::steady_clock::now();
        const auto closed = close();
        const int expected_error = terminal_error ? ENOSPC : 0;
        Require(held && fault.retired_prefixes.load() != 0,
                "epoch stop did not reach the joined-producer admission boundary");
        Require(axiom::ShutdownTestPeer::TerminalError(database) == expected_error &&
                closed.ToString() == axiom::Status::FromError(
                    std::error_code(expected_error, std::system_category())).ToString() &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() < 5,
                "epoch stop aborted, hung, or replaced the owner's terminal result");
        Require(database.RoutingStateRequiresReopen() &&
                axiom::ShutdownTestPeer::JoinedBeforeRoutingRetirement(database),
                "epoch stop escaped its joined worker/route ownership");
        Require(close().ToString() == closed.ToString(), "repeated epoch stop changed its result");
        Require(axiom::ShutdownTestPeer::FinalRoutingDrainAfterObservers(database),
                "epoch stop released live ownership or retained routing/workspace debt");
    }
    fault.enabled.store(false, std::memory_order_release);
    {
        axiom::Database database(config);
        auto iterator = database.NewIterator();
        iterator->SeekToFirst();
        for (size_t i = 0; i != count; ++i) {
            std::vector<uint8_t> value;
            const auto status = database.Get({}, key(i), &value);
            if (i % 31 == 0) {
                Require(status.IsNotFound(), "epoch stop recovery resurrected a deletion");
                continue;
            }
            Ok(status);
            Require(std::string(value.begin(), value.end()) == CompactValue(i) &&
                    iterator->Valid() && iterator->key().ToString() == key(i) &&
                    iterator->value().ToString() == CompactValue(i),
                    "epoch stop recovery changed the accepted model");
            iterator->Next();
        }
        Require(!iterator->Valid() && iterator->status().ok(), "epoch stop recovery has extra records");
        iterator.reset();
        Ok(database.Put({}, key(count), "after-recovery"));
        database.Shutdown();
    }
    std::cout << "PASS epoch stop before route admission: " << (terminal_error ? "ENOSPC" : "healthy")
              << "; all workers joined, debt retired, complete model reopened\n";
}

void CheckCompactionFailure(const std::filesystem::path& root, const char* refused_site,
                            bool durable_fragments, bool active_routes, bool healthy_stop = false) {
    axiom::DatabaseConfig config;
    config.data_directory = root.string();
    config.disable_wal = true;
    config.size_tiered = true;
    config.rolling_bottom = !durable_fragments;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    config.k_l0 = config.k_general = 8;
    config.num_memtables = 8;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 48u << 20;
    config.resident_pipeline_budget_bytes = 96u << 20;
    config.memtable_expected_entry_bytes = 128;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = config.num_flush_sort_threads = config.num_compaction_threads = 4;
    config.merge_partitions = 2;
    config.trlmap_bit_space_power = 14;
    config.trlmap_lookahead_bits = 19;
    config.trlmap_governor_fpr = 0.05;
    config.chunk_num_pages = 1;
    config.malloc_trim_interval_ms = 0;
    // Four physical SST payloads supply more than one seal in each of the
    // two partitions, even with empty values and deleted fixture keys.
    // The larger case uses the existing ~12M-record crash-fixture scale:
    // hash domains then contain multiple full route batches before producers
    // finish. The hook must prove that overlap; the count alone is no proof.
    const size_t count = (active_routes ? 24u : 4u) *
        axiom::BucketMetadata::PAGES_PER_SSTABLE * 4096u / 128u;
    {
        axiom::Database database(config);
        for (size_t i = 0; i < count; ++i) {
            const auto key = CompactKey(i), value = CompactValue(i);
            Ok(database.Put({}, key, value));
            if (i % 31 == 0) Ok(database.Delete({}, key));
        }
        database.Shutdown(); // Every expected record is already durable.
    }
    Fault fault;
    fault.after_fragment = true;
    fault.site = refused_site;
    fault.boundary = active_routes ? "compaction-stream-routes-applied-with-active-producers" :
                    durable_fragments ? "compaction-durable-fragment" :
                                        "compaction-stream-frontier-published";
    {
        axiom::Database database(config);
        database.BeginShutdown(); // Suppress optional admission; manual work is explicit.
        axiom::ShutdownTestPeer::Quiesce(database);
        if (healthy_stop) fault.healthy_database = &database;
        axiom::ShutdownTestPeer::Hook(database, &Fault::Refuse, &fault);
        RecoverOnExit recovery{fault};
        auto compaction = healthy_stop ? axiom::ShutdownTestPeer::LaunchJoinedCompaction(database, durable_fragments) :
            std::async(std::launch::async, [&] {
            return durable_fragments ? axiom::ShutdownTestPeer::CompactDurableFragments(database)
                                     : database.CompactRange();
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (fault.fired.load(std::memory_order_acquire) == 0 &&
               compaction.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const bool refused = fault.fired.load(std::memory_order_acquire) != 0;
        if (!refused) fault.enabled.store(false, std::memory_order_release);
        MemoryObserver observer(database);
        if (healthy_stop) {
            const auto started = std::chrono::steady_clock::now();
            database.Shutdown();
            const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            const auto result = compaction.get();
            std::cerr << "[healthy-close-fixture] boundary=" << fault.boundary
                      << " observed=" << fault.retired_prefixes.load()
                      << " seconds=" << elapsed << " compaction=" << result.ToString() << '\n';
            Require(refused && fault.retired_prefixes.load() != 0, "healthy close did not stop after publication");
            Require(result.code() == axiom::Status::Code::kShutdownInProgress && elapsed < 5,
                    "healthy close finished the held maintenance body or hid its stop");
            Require(database.RoutingStateRequiresReopen() && axiom::ShutdownTestPeer::HealthyJoined(database),
                    "healthy close freed routing observers or released live memory charges");
            Require(observer.Stop() != 0, "healthy close memory observer did not run");
            database.Shutdown(); // successful terminal close is repeatable
        } else {
        axiom::ShutdownTestPeer::BeginErrorClose(database);
        const auto result = compaction.get(); // All manual borrowed owners join first.
        std::cerr << "[io-close-fixture] publication=" << fault.boundary
                  << " observed=" << fault.retired_prefixes.load()
                  << " refusals=" << fault.fired.load()
                  << " sites=" << fault.sites_seen.load()
                  << " compaction=" << result.ToString() << '\n';
        Require(refused && fault.retired_prefixes.load(std::memory_order_acquire) != 0,
                "compaction fixture did not refuse after its required publication boundary");
        Require(result.IsIOError(), "manual compaction hid its terminal I/O refusal");
        bool close_failed = false;
        try { database.Shutdown(); }
        catch (const axiom::IoShutdownError& error) { close_failed = error.code().value() == ENOSPC; }
        Require(close_failed, "partial compaction close reported success");
        Require(axiom::ShutdownTestPeer::JoinedBeforeRoutingRetirement(database),
                "failed close invalidated observers or left I/O owners active");
        Require(observer.Stop() != 0, "failed close memory observer did not run");
        }
        Require(axiom::ShutdownTestPeer::FinalRoutingDrainAfterObservers(database),
                "terminal routing destruction retained route or workspace debt");
    }
    fault.enabled.store(false, std::memory_order_release);
    {
        axiom::Database database(config);
        database.BeginShutdown();
        auto iterator = database.NewIterator();
        iterator->SeekToFirst();
        for (size_t i = 0; i < count; ++i) {
            if (i % 31 == 0) continue;
            const auto key = CompactKey(i), value = CompactValue(i);
            Require(iterator->Valid() && iterator->key().ToString() == key &&
                        iterator->value().ToString() == value,
                    "partial-compaction recovery lost, duplicated or resurrected a durable record");
            iterator->Next();
        }
        Require(!iterator->Valid() && iterator->status().ok(), "partial-compaction recovery has extra records");
        iterator.reset();
        Ok(database.Put({}, "after-recovery", "writable"));
        database.Shutdown();
    }
    std::cout << "post-publication " << fault.boundary << ' ' << (healthy_stop ? "healthy-stop" : refused_site) << ": full " << count
              << "-key tombstone/empty-value recovery and drain PASS\n";
}
}

int main(int argc, char** argv) {
    const char* temporary = std::getenv("TMPDIR");
    std::string pattern = std::string(temporary ? temporary : "/tmp") + "/axiom-io-close.XXXXXX";
    const char* directory = ::mkdtemp(pattern.data());
    if (!directory) return 1;
    const std::filesystem::path root(directory);
    try {
        if (argc == 1) {
            CheckFlushFailure(root);
            CheckForegroundFlush(root / "foreground");
            CheckForegroundFlush(root / "begin-shutdown", true);
            CheckCoverageFailure(root / "coverage");
            CheckBufferedMetadataRewrite(root / "metadata-write", false);
            CheckBufferedMetadataRewrite(root / "metadata-fsync", true);
            CheckDurabilityFailure(root / "sst-fsync", "flush-sst-fsync");
            CheckDurabilityFailure(root / "directory-fsync", "flush-directory-fsync");
            CheckMissingCompactionSst(root / "missing-stat", "cmp-sst-stat");
            CheckMissingCompactionSst(root / "missing-open", "cmp-sst-open");
            CheckEpochAdmissionStop(root / "epoch-healthy-stop", false);
            CheckEpochAdmissionStop(root / "epoch-terminal-stop", true);
        }
        else if (argc == 2 && std::string(argv[1]) == "--epoch-route-stop") {
            CheckEpochAdmissionStop(root / "epoch-healthy-stop", false);
            CheckEpochAdmissionStop(root / "epoch-terminal-stop", true);
        }
        else if (argc == 2 && std::string(argv[1]) == "--begin-shutdown") {
            CheckForegroundFlush(root / "begin-shutdown", true);
        }
        else if (argc == 2 && std::string(argv[1]) == "--missing-sst-stat") {
            CheckMissingCompactionSst(root / "missing-stat", "cmp-sst-stat");
        }
        else if (argc == 2 && std::string(argv[1]) == "--missing-sst-open") {
            CheckMissingCompactionSst(root / "missing-open", "cmp-sst-open");
        }
        else if (argc == 2 && std::string(argv[1]) == "--metadata-rewrite") {
            CheckBufferedMetadataRewrite(root / "metadata-write", false);
            CheckBufferedMetadataRewrite(root / "metadata-fsync", true);
        }
        else if (argc == 2 && std::string(argv[1]) == "--sst-fsync") {
            CheckDurabilityFailure(root / "sst-fsync", "flush-sst-fsync");
        }
        else if (argc == 2 && std::string(argv[1]) == "--directory-fsync") {
            CheckDurabilityFailure(root / "directory-fsync", "flush-directory-fsync");
        }
        else if (argc == 2 && std::string(argv[1]) == "--truncated-sst") {
            CheckTruncatedCompactionSst(root / "truncated-sst");
        }
        else if (argc >= 2 && argc <= 4) {
            const bool durable_fragments = argc == 3 && std::string(argv[2]) == "--durable-fragments";
            const bool active_routes = (argc >= 3 && std::string(argv[2]) == "--active-routes");
            const bool healthy_stop = std::string(argv[1]) == "healthy-stop";
            ::setenv("AXIOM_DURABLE_FRAGMENT_SST_QUANTUM", "1", 1); // Fixture only.
            ::setenv("AXIOM_ROUTE_STREAMING", durable_fragments ? "0" : "1", 1);
            CheckCompactionFailure(root / "compaction", argv[1], durable_fragments, active_routes, healthy_stop);
        } else return 2;
        std::filesystem::remove_all(root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::cerr << "failed fixture retained at " << root << '\n';
        return 1;
    }
}
