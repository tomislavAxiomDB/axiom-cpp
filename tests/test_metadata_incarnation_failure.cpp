#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "background_error_fixture.h"
#include "database.h"
#include "physical_run_lifetime.h"
#include "wal_frame.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>

namespace axiom {
struct ShutdownTestPeer {
    using Owners = std::unordered_map<uint16_t, std::shared_ptr<const BucketMetadata>>;
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static void Pause(DB& db, bool pause) {
        auto& native = Native(db);
        {
            std::lock_guard<std::mutex> lock(native.compacting_mutex_);
            native.manual_compaction_active_.store(pause, std::memory_order_release);
        }
        native.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
            native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
            native.trl_map_->StopLevelLoadWorkers();
        }
    }
    static void SetNext(DB& db, uint64_t next) {
        auto& native = Native(db);
        std::unique_lock<std::shared_mutex> lock(native.bucket_metadata_mutex_);
        native.next_fd_cache_incarnation_ = next;
    }
    static uint64_t Next(DB& db) {
        auto& native = Native(db);
        std::shared_lock<std::shared_mutex> lock(native.bucket_metadata_mutex_);
        return native.next_fd_cache_incarnation_;
    }
    static Owners Capture(DB& db) {
        auto& native = Native(db);
        std::shared_lock<std::shared_mutex> lock(native.bucket_metadata_mutex_);
        return {native.bucket_metadata_.begin(), native.bucket_metadata_.end()};
    }
    static bool SamePublished(DB& db, const Owners& expected) {
        auto& native = Native(db);
        std::shared_lock<std::shared_mutex> lock(native.bucket_metadata_mutex_);
        if (native.bucket_metadata_.size() != expected.size()) return false;
        Database::ReadMetadataDomain::Lease lease;
        Database::ReadMetadataDomain::Guard view(native.read_metadata_, lease);
        if (view->buckets.size() != expected.size()) return false;
        for (const auto& [id, md] : expected) {
            const auto writer = native.bucket_metadata_.find(id);
            const auto reader = view->buckets.find(id);
            if (writer == native.bucket_metadata_.end() || writer->second != md ||
                reader == view->buckets.end() || reader->second != md || !md->fd_cache_incarnation ||
                !md->physical_files || !md->physical_view || md->physical_files->file_number() != md->file_number)
                return false;
        }
        return true;
    }
    static void Replace(DB& db, uint16_t id) {
        auto& native = Native(db);
        Database::MetadataWriteGuard guard(native);
        BucketMetadata md = *native.bucket_metadata_.at(id);
        native.PublishBucketMetadataLocked(id, std::move(md));
    }
    static void PublishMissingFile(DB& db, uint16_t id) {
        auto& native = Native(db);
        Database::MetadataWriteGuard guard(native);
        BucketMetadata md = *native.bucket_metadata_.at(id);
        md.sstable_ids.push_back(md.sstable_ids.back() + 1);
        native.PublishBucketMetadataLocked(id, std::move(md));
    }
    static bool CompleteSources(DB& db) { return Native(db).L0GenerationReadyOnDisk(); }
    static int Error(DB& db) { return Native(db).shutdown_io_.error(); }
    static bool Terminal(DB& db) {
        auto& native = Native(db);
        return native.shutdown_flag_.load(std::memory_order_acquire) &&
            native.RoutingStateRequiresReopen() && native.shutdown_io_.closing();
    }
    static bool Joined(DB& db) {
        auto& native = Native(db);
        // The unchanged public fixture passes no shared compaction workspace
        // budget. Unlike private-config terminal compactions, it cannot retain
        // a WorkspaceReservation until Database destruction.
        if (!native.shutdown_complete_.load() || native.in_flight_flushes_.load() ||
            native.in_flight_compactions_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests() || native.memtable_budget_->GetSnapshot().reserved_bytes ||
            native.memtable_budget_->GetSnapshot().workspace_reserved_bytes) return false;
        for (const auto& worker : native.flush_threads_) if (worker.joinable()) return false;
        for (const auto& worker : native.compaction_threads_) if (worker.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
    static std::string Wal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_); return native.current_wal_file_path_;
    }
    static void Hook(DB& db, std::function<void(const char*)> hook) { db.SetIngestTestHook(std::move(hook)); }
};
}
namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Files = std::map<fs::path, Bytes>;
using Model = std::map<std::string, std::string>;
void Require(bool okay, const char* why) { if (!okay) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void Exact(const Status& status) {
    const auto expected = Status::FromError(std::error_code(EOVERFLOW, std::system_category()));
    Require(status.code() == expected.code() && status.message() == expected.message(),
            "metadata exhaustion lost exact EOVERFLOW mapping");
}
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read retained database authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
Files DataFiles(const fs::path& directory) {
    Files files;
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto name = entry.path().filename().string(), extension = entry.path().extension().string();
        if (name.rfind("bucket-", 0) != 0 || !entry.is_regular_file()) continue;
        if (extension == ".sst" || extension == ".trl" || extension == ".marker" ||
            extension == ".rmeta" || extension == ".rmanifest" || extension == ".vpmeta" ||
            extension == ".bmeta" || extension == ".csmeta" || name.find(".rfrag-") != std::string::npos ||
            name.find(".rdel-") != std::string::npos)
            files.emplace(entry.path(), Read(entry.path()));
    }
    return files;
}
void Preserved(const Files& files) {
    for (const auto& [path, bytes] : files) Require(Read(path) == bytes, "exhaustion changed or retired durable authority");
}
class Capture final : public Logger {
public:
    explicit Capture(fs::path directory) : Logger(LogLevel::Info), directory_(std::move(directory)) {}
    std::atomic<bool> reached{false}, captured{false}, capture_failed{false};
    Files AtFailure() { std::lock_guard<std::mutex> lock(mutex_); return files_; }
private:
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        std::cerr << message;
        if (message.find("[metadata-incarnation-exhausted]") == std::string_view::npos || reached.exchange(true)) return {};
        // The tiny fixture's single produced range is already durable at this
        // metadata boundary. No DB mutex is reentered by this file inventory.
        try {
            std::lock_guard<std::mutex> lock(mutex_); files_ = DataFiles(directory_); captured = true;
        } catch (...) { capture_failed = true; }
        return {};
    }
    const fs::path directory_;
    std::mutex mutex_;
    Files files_;
};
struct Drain {
    DB& db; bool active = true;
    ~Drain() { if (active) { db.BeginShutdown(); (void)db.Close(); } }
};
Options Fixture(const std::shared_ptr<Capture>& logger) {
    auto options = background_fixture::Options();
    options.logger = logger;
    options.abort_on_invariant_violation = true; // finite exhaustion is not a bug abort
    return options;
}
void Add(DB& db, unsigned round, Model& model, bool flush) {
    for (unsigned i = 0; i < 3; ++i) {
        const auto key = "key-" + std::to_string(i), value = "round-" + std::to_string(round);
        Ok(db.Put({}, key, value)); model[key] = value;
    }
    Ok(db.SyncWAL()); if (flush) Ok(db.Flush());
}
void Check(DB& db, const Model& model) {
    for (const auto& [key, expected] : model) {
        Bytes value; Ok(db.Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "reopen changed acknowledged value");
    }
    Model actual; auto cursor = db.NewIterator();
    for (cursor->SeekToFirst(); cursor->Valid(); cursor->Next())
        actual.emplace(cursor->key().ToString(), cursor->value().ToString());
    Ok(cursor->status()); Require(actual == model, "reopen differs from complete expected model");
}
void LastIdentity(DB& db, const Peer::Owners& held) {
    Require(Peer::Next(db) == 0, "last valid incarnation did not advance to exhausted sentinel");
    bool last = false;
    for (const auto& [id, md] : held) {
        (void)id;
        Require(md->fd_cache_incarnation && md->physical_files && md->physical_view,
                "published metadata lacks physical identity/lease");
        last = last || md->fd_cache_incarnation == UINT64_MAX;
    }
    Require(last, "actual publication did not consume the last valid incarnation");
}
void WaitFailure(DB& db, Capture& logger) {
    background_fixture::Wait([&] {
        return Peer::Error(db) == EOVERFLOW && Peer::Terminal(db) &&
            (logger.captured.load() || logger.capture_failed.load());
    }, "real metadata exhaustion did not notify the native owner");
    Require(logger.captured && !logger.capture_failed, "failed to capture accepted physical outputs");
}
void Independent(DB& db) { Ok(db.Put({}, "independent", "healthy")); Ok(db.SyncWAL()); }
void Finish(std::unique_ptr<DB>& db, Drain& drain, const Options& options, const fs::path& path,
            Peer::Owners& held, const Model& model, const Files& prior, const Files& produced,
            const std::string& wal = {}, const Bytes& wal_before = {}) {
    Require(Peer::Next(*db) == 0 && Peer::SamePublished(*db, held), "failed publication installed/reused metadata ownership");
    Exact(db->Close()); Exact(db->Close());
    Require(Peer::Joined(*db), "terminal Close left native jobs or budget ownership live");
    drain.active = false;
    Preserved(prior); Preserved(produced);
    if (!wal.empty()) {
        const auto after = Read(wal);
        Require(after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), after.begin()),
                "exhaustion discarded acknowledged WAL prefix");
    }
    // Release the held reader/physical leases before recovery: a mistakenly
    // queued retirement must not be concealed by the fixture's retained view.
    held.clear(); db.reset(); Preserved(prior); Preserved(produced);
    Ok(DB::Open(options, path.string(), &db)); Check(*db, model); Ok(db->Resume()); Ok(db->Close());
}
void Flush(const fs::path& root) {
    const auto path = root / "db";
    auto logger = std::make_shared<Capture>(path); const auto options = Fixture(logger);
    std::unique_ptr<DB> db, other;
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "other").string(), &other));
    Peer::Pause(*db, true); Drain drain{*db}; Model model;
    Peer::SetNext(*db, UINT64_MAX); Add(*db, 0, model, true);
    auto original = Peer::Capture(*db); LastIdentity(*db, original);
    Require(original.size() == 1, "fixture first Flush created unexpected publications");
    const auto id = original.begin()->first;
    Peer::Replace(*db, id);
    auto held = Peer::Capture(*db); LastIdentity(*db, held);
    Require(held.at(id)->physical_files == original.at(id)->physical_files &&
                held.at(id)->fd_cache_incarnation == original.at(id)->fd_cache_incarnation,
            "replacement at exhausted counter changed physical identity");
    Check(*db, model); // exercise the old cache identity before the refused publication
    const auto prior = DataFiles(path);
    Add(*db, 1, model, false);
    const auto wal = Peer::Wal(*db); const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "flush failure has no acknowledged WAL frame");
    Exact(db->Flush()); WaitFailure(*db, *logger);
    Exact(db->Resume()); Exact(db->Put({}, "refused", "never")); Independent(*other);
    const auto produced = logger->AtFailure();
    Require(produced.size() > prior.size(), "second real Flush did not produce its physical output");
    original.clear();
    Finish(db, drain, options, path, held, model, prior, produced, wal, wal_before);
    Ok(other->Close());
}
void Compaction(const fs::path& root) {
    const auto path = root / "db";
    auto logger = std::make_shared<Capture>(path); const auto options = Fixture(logger);
    std::unique_ptr<DB> db, other;
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "other").string(), &other));
    Peer::Pause(*db, true); Drain drain{*db}; Model model;
    Add(*db, 0, model, true); Peer::SetNext(*db, UINT64_MAX); Add(*db, 1, model, true);
    auto held = Peer::Capture(*db); LastIdentity(*db, held);
    Require(held.size() == 2 && Peer::CompleteSources(*db), "compaction has no complete two-run cohort");
    Check(*db, model); const auto prior = DataFiles(path);
    Ok(db->Put({}, "wal-only", "acknowledged")); model["wal-only"] = "acknowledged"; Ok(db->SyncWAL());
    const auto wal = Peer::Wal(*db); const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "compaction failure has no acknowledged WAL frame");
    Peer::Pause(*db, false); WaitFailure(*db, *logger);
    Exact(db->Resume()); Exact(db->Put({}, "refused", "never")); Independent(*other);
    const auto produced = logger->AtFailure();
    Require(produced.size() > prior.size(), "actual compaction did not register a durable output");
    Finish(db, drain, options, path, held, model, prior, produced, wal, wal_before);
    Ok(other->Close());
}
void Ingest(const fs::path& root) {
    const auto path = root / "db", bundle = root / "bundle";
    auto logger = std::make_shared<Capture>(path); const auto options = Fixture(logger);
    std::unique_ptr<DB> db, other;
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "other").string(), &other));
    Peer::Pause(*db, true); Drain drain{*db}; Model model;
    Add(*db, 0, model, true); auto held = Peer::Capture(*db); Check(*db, model);
    const auto prior = DataFiles(path);
    bool emitted = false;
    Ok(SstFileWriter::Write({}, bundle.string(), [&](auto* record, bool* end) {
        if (emitted) { *end = true; return Status{}; }
        record->key = "imported"; record->value = "committed"; emitted = true; return Status{};
    }));
    std::atomic<bool> committed{false};
    Peer::Hook(*db, [&](const char* phase) {
        if (std::string_view(phase) == "after_commit") {
            committed = true; Peer::SetNext(*db, 0);
        }
    });
    const auto status = db->IngestExternalFile(bundle.string());
    Require(committed && status.code() == Status::Code::kIncomplete,
            "postcommit exhaustion was reported as rollback instead of Incomplete");
    WaitFailure(*db, *logger);
    Require(db->Resume().code() == Status::Code::kIncomplete &&
                db->Put({}, "refused", "never").code() == Status::Code::kIncomplete,
            "ingest recovery requirement was cleared or concealed");
    const auto produced = logger->AtFailure();
    Require(produced.size() > prior.size(), "committed import has no retained public authority");
    model["imported"] = "committed"; Independent(*other);
    // Clear only after the synchronous ingest caller has returned. No other
    // ingest is admitted to this fixture and this hook has no worker borrower.
    Peer::Hook(*db, {});
    Finish(db, drain, options, path, held, model, prior, produced);
    Ok(other->Close());
}
void OpenFailure(const fs::path& path) {
    const auto options = background_fixture::Options();
    std::unique_ptr<DB> db;
    Ok(DB::Open(options, path.string(), &db));
    Peer::Pause(*db, true); Drain drain{*db}; Model model;
    Add(*db, 0, model, true);
    auto held = Peer::Capture(*db);
    Require(held.size() == 1, "open-failure fixture did not create one run");
    const auto prior = DataFiles(path);
    bool refused = false;
    try { Peer::PublishMissingFile(*db, held.begin()->first); }
    catch (const IoShutdownError&) { refused = true; }
    Require(refused && Peer::Error(*db) == ENOENT && Peer::SamePublished(*db, held),
            "file-open failure escaped its owner or changed published metadata");
    const auto closed = db->Close();
    const auto expected = Status::FromError(std::error_code(ENOENT, std::system_category()));
    Require(closed.code() == expected.code() && closed.message() == expected.message(),
            "file-open failure lost its exact error at Close");
    drain.active = false;
    held.clear(); db.reset(); Preserved(prior);
    Ok(DB::Open(options, path.string(), &db)); Check(*db, model); Ok(db->Close());
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-metadata-incarnation-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        Require(argc <= 2, "unexpected fixture arguments");
        const std::string mode = argc == 2 ? argv[1] : "all";
        Require(mode == "all" || mode == "--flush" || mode == "--compaction" || mode == "--ingest" || mode == "--open-failure", "unknown fixture mode");
        if (mode == "all" || mode == "--flush") Flush(fs::path(directory) / "flush");
        if (mode == "all" || mode == "--compaction") Compaction(fs::path(directory) / "compaction");
        if (mode == "all" || mode == "--ingest") Ingest(fs::path(directory) / "ingest");
        if (mode == "all" || mode == "--open-failure") OpenFailure(fs::path(directory) / "open-failure");
        fs::remove_all(directory);
        std::cout << "PASS metadata incarnation exhaustion ownership and recovery mode=" << mode << '\n'; return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
