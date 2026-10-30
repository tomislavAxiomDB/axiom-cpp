#include "axiom/db.h"
#include "database.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "column_family_registry.h"
#include "wal_frame.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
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
                       !axiom::ShutdownTestPeer::CompactionStopped(*fault.healthy_database))
                    std::this_thread::yield();
            }
            return 0;
        }
        if (fault.healthy_database != nullptr) return 0;
        if (!fault.enabled.load(std::memory_order_acquire) || std::strcmp(site, fault.site) != 0)
            return 0;
        if (fault.after_fragment && fault.retired_prefixes.load(std::memory_order_acquire) == 0) return 0;
        fault.fired.fetch_add(1, std::memory_order_release);
        return ENOSPC;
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
        accepted[key] = std::string(128, static_cast<char>('A' + i % 20));
        Ok(failing->Put({}, key, accepted[key]));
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

void CheckForegroundFlush(const std::filesystem::path& root) {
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
        // Enough fixture payload to fill every configured generation behind
        // the held flush. This is an insertion ceiling, not an engine batch.
        const size_t limit = FixtureOptions().memory_budget_bytes / 128u;
        for (size_t i = 0; i < limit; ++i) {
            const auto status = database->Put({}, "blocked/" + std::to_string(i), std::string(128, 'x'));
            if (!status.ok()) return status;
        }
        return axiom::Status::OK();
    });
    const bool writer_waiting = writer.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout;
    auto close = std::async(std::launch::async, [&] { return database->Close(); });
    const bool drained = close.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!drained) fault.enabled.store(false, std::memory_order_release);
    const auto flush_status = flush.get(), writer_status = writer.get(), close_status = close.get();
    std::cerr << "[io-close-foreground] drained=" << drained << " flush=" << flush_status.ToString()
              << " writer=" << writer_status.ToString() << " close=" << close_status.ToString() << '\n';
    Require(writer_waiting, "fixture writer did not wait behind refused flush");
    // A loop iteration admitted before close propagates the storage error;
    // one reaching Ready after the close request is rejected as shutdown.
    const bool writer_rejected = writer_status.IsIOError() ||
        writer_status.code() == axiom::Status::Code::kShutdownInProgress;
    Require(drained && flush_status.IsIOError() && writer_rejected && close_status.IsIOError(),
            "terminal close did not release foreground flush/write ownership with its I/O error");
    std::cout << "foreground Flush and blocked Put release before terminal retirement PASS\n";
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
    Require(waiting && drained && flush_status.IsIOError() && close_status.IsIOError(),
            "close failed to wake coverage retry before acquiring exclusive API ownership");
    Require(database->Close().ToString() == close_status.ToString(),
            "repeated close lost the coverage publication error");
    std::cout << "WAL coverage retry wakes and preserves terminal I/O error PASS\n";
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
            CheckCoverageFailure(root / "coverage");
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
