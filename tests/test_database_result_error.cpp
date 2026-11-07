#include "axiom/db.h"
#include "background_error_fixture.h"
#include "database.h"
#include "wal_frame.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <pthread.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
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
        }
    }
    static std::string CurrentWal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_);
        return native.current_wal_file_path_;
    }
    static void BreakSourceExtent(DB& db) {
        auto& native = Native(db);
        const auto runs = native.bucket_id_allocator_->GetCompleteRunsInTier(0);
        if (runs.size() != native.config_.k_l0 || !native.L0GenerationReadyOnDisk())
            throw std::runtime_error("fixture has no full source cohort");
        Database::MetadataWriteGuard guard(native);
        const auto found = native.bucket_metadata_.find(static_cast<uint16_t>(runs.front().id));
        if (found == native.bucket_metadata_.end() || found->second->chunks.empty())
            throw std::runtime_error("fixture source has no required extent");
        BucketMetadata broken = *found->second;
        broken.chunks.front().readable_end_page_index =
            broken.sstable_ids.size() * BucketMetadata::PAGES_PER_SSTABLE + 1;
        // Only the immutable live image is malformed. Persisted metadata and
        // every source SST remain valid recovery authority.
        native.PublishBucketMetadataLocked(found->first, std::move(broken));
    }
    static void CoverageFault(DB& db, std::atomic<unsigned>& fired) {
        Native(db).wal_before_coverage_test_hook_ = [&fired] {
            // Background coverage is allowed to complete normally. Exercise
            // the foreground ForceFlush catch after the real producer drains.
            if (current_io_retry_job == nullptr && fired.fetch_add(1) == 0)
                throw std::system_error(EBADF, std::system_category(), "coverage fixture fd");
        };
    }
    static void ClearCoverageFault(DB& db) { Native(db).wal_before_coverage_test_hook_ = {}; }
    static bool TerminalNotified(DB& db) {
        auto& native = Native(db);
        return native.shutdown_flag_.load(std::memory_order_acquire) && native.RoutingStateRequiresReopen();
    }
    static bool SourceRetained(DB& db) {
        auto& native = Native(db);
        bool retained;
        { std::lock_guard<std::mutex> lock(native.flush_queue_mutex_); retained = !native.flushing_sets_.empty(); }
        return retained && native.memtable_budget_->GetSnapshot().reserved_bytes != 0;
    }
    static bool Joined(DB& db) {
        const auto& native = Native(db);
        if (!native.shutdown_complete_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests()) return false;
        for (const auto& worker : native.flush_threads_) if (worker.joinable()) return false;
        for (const auto& worker : native.compaction_threads_) if (worker.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable() &&
            native.memtable_budget_->GetSnapshot().reserved_bytes == 0;
    }
};
}

namespace {
using namespace axiom;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const char* reason) { if (!condition) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void Exact(const Status& status, int error) {
    const auto expected = Status::FromError(std::error_code(error, std::system_category()));
    Require(status.ToString() == expected.ToString(), "checked failure changed errno or status");
}
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read authority " + path.string());
    return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>{});
}
std::map<fs::path, Bytes> Sources(const fs::path& path) {
    std::map<fs::path, Bytes> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst") sources.emplace(file.path(), Read(file.path()));
    return sources;
}
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    size_t Count(const std::string& needle) {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t count = 0, at = 0;
        while ((at = text_.find(needle, at)) != std::string::npos) { ++count; at += needle.size(); }
        return count;
    }
private:
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        text_.append(message);
        std::cerr << message;
        return {};
    }
    std::mutex mutex_;
    std::string text_;
};
struct Pause {
    DB& db; bool active = true;
    explicit Pause(DB& database) : db(database) { ShutdownTestPeer::Pause(db, true); }
    void Release() { if (active) { active = false; ShutdownTestPeer::Pause(db, false); } }
    ~Pause() { Release(); }
};
std::string Key(unsigned i) { return "key-" + std::to_string(i); }
void AddRound(DB& db, unsigned round, Model& model) {
    for (unsigned i = 0; i < 128; ++i) {
        const auto key = Key(i);
        const auto value = i % 7 ? std::string(32, static_cast<char>('a' + round)) : std::string();
        Ok(db.Put({}, key, value)); model[key] = value;
        if (i % 5 == 0) { Ok(db.Delete({}, key)); model.erase(key); }
    }
    Ok(db.SyncWAL());
}
void CheckModel(DB& db, const Model& model) {
    for (unsigned i = 0; i < 128; ++i) {
        Bytes value; const auto status = db.Get({}, Key(i), &value);
        const auto found = model.find(Key(i));
        if (found == model.end()) Require(status.IsNotFound(), "deleted key reappeared");
        else { Ok(status); Require(std::string(value.begin(), value.end()) == found->second, "value changed"); }
    }
    Model actual;
    auto cursor = db.NewIterator(); Require(static_cast<bool>(cursor), "iterator allocation failed");
    for (cursor->SeekToFirst(); cursor->Valid(); cursor->Next())
        actual.emplace(cursor->key().ToString(), cursor->value().ToString());
    Ok(cursor->status()); Require(actual == model, "reopened iterator differs from full model");
}
struct Fault {
    IoRetryContext* owner = nullptr;
    bool allocation = false;
    bool stale_claim = false;
    std::atomic<unsigned> fired{0};
    std::atomic<unsigned> claim_arrivals{0};
    std::atomic<bool> claim_wait_expired{false};
    static int Hook(void* opaque, const char* site) noexcept {
        auto& fault = *static_cast<Fault*>(opaque);
        if (fault.stale_claim && !std::strcmp(site, "compaction-before-claim")) {
            const unsigned arrival = fault.claim_arrivals.fetch_add(1) + 1;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            // Both real coordinators must pass entry admission and prepare
            // the same candidate before the first may own it. Keep the second
            // outside the claim mutex until the first reports the real extent
            // error; then it must reject its stale candidate before allocation.
            while (arrival == 1 ? fault.claim_arrivals.load() < 2 :
                   arrival == 2 && fault.owner->error() == 0) {
                if (std::chrono::steady_clock::now() >= until) {
                    fault.claim_wait_expired.store(true); break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return 0;
        }
        if (fault.allocation) return 0;
        if (std::strcmp(site, "flush-runmeta") && std::strcmp(site, "flush-parallel-meta")) return 0;
        fault.fired.fetch_add(1);
        return EILSEQ;
    }
};
std::atomic<Fault*> allocation_fault{nullptr};
struct Observe {
    explicit Observe(Fault& fault) { Require(allocation_fault.exchange(&fault) == nullptr, "overlapping allocation fixtures"); }
    ~Observe() { allocation_fault.store(nullptr); }
};
enum class Mode { FlushAllocation, FlushMetadata, CompactionExtent, Coverage };
void RunCase(const fs::path& root, Mode mode) {
    fs::create_directories(root);
    auto options = background_fixture::Options();
    options.abort_on_invariant_violation = mode != Mode::Coverage;
    auto log = std::make_shared<Capture>(); options.logger = log;
    Fault fault; // borrowed hooks remain alive until every DB owner is joined
    std::atomic<unsigned> coverage_fired{0};
    std::unique_ptr<DB> db, independent;
    const auto path = root / "db";
    Ok(DB::Open(options, path.string(), &db));
    auto independent_options = options;
    independent_options.logger = std::make_shared<Capture>();
    Ok(DB::Open(independent_options, (root / "independent").string(), &independent));
    Pause pause(*db);
    Model model;
    AddRound(*db, 0, model); Ok(db->Flush());
    AddRound(*db, 1, model);
    if (mode == Mode::CompactionExtent) Ok(db->Flush());
    Ok(db->Put({}, "wal-retained", "acknowledged-unflushed"));
    model["wal-retained"] = "acknowledged-unflushed";
    Ok(db->SyncWAL());
    const auto sources = Sources(path);
    Require(!sources.empty(), "fixture lacks committed source SSTs");
    const fs::path wal = ShutdownTestPeer::CurrentWal(*db);
    const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "required WAL lacks an acknowledged frame");
    const int expected = mode == Mode::FlushAllocation ? ENOMEM : EILSEQ;
    const size_t allocated_before = log->Count("[tiering] alloc-out");
    fault.owner = &ShutdownTestPeer::Context(*db);
    fault.allocation = mode == Mode::FlushAllocation;
    Observe observe(fault);
    if (mode == Mode::CompactionExtent) {
        ShutdownTestPeer::BreakSourceExtent(*db);
        fault.stale_claim = true;
        fault.owner->SetTestFault(&Fault::Hook, &fault);
        pause.Release();
        background_fixture::Wait([&] { return fault.owner->error() == EILSEQ; },
                                "automatic compaction did not report returned metadata error");
    } else if (mode == Mode::Coverage) {
        ShutdownTestPeer::CoverageFault(*db, coverage_fired);
        Exact(db->Flush(), expected);
        Require(coverage_fired.load() == 1, "foreground coverage catch was not reached exactly once");
        ShutdownTestPeer::ClearCoverageFault(*db);
    } else {
        fault.owner->SetTestFault(&Fault::Hook, &fault);
        Exact(db->Flush(), expected);
        Require(fault.fired.load() == 1, "actual flush refusal did not occur exactly once");
        Require(ShutdownTestPeer::SourceRetained(*db), "failed flush discarded its source reservation");
        Require(log->Count("[flush-unpublished-output]") == 1, "returned flush error bypassed native boundary");
    }
    background_fixture::Wait([&] { return ShutdownTestPeer::TerminalNotified(*db); },
                            "terminal error did not notify native waiters");
    Exact(db->Resume(), expected); Exact(db->Put({}, "refused", "never-admitted"), expected);
    Ok(independent->Put({}, "independent", "alive")); Ok(independent->SyncWAL()); Ok(independent->Flush());
    Exact(db->Close(), expected); Exact(db->Close(), expected);
    Require(ShutdownTestPeer::Joined(*db), "failed Close did not join owners and release source reservations");
    if (mode == Mode::CompactionExtent) {
        Require(fault.claim_arrivals.load() == 2 && !fault.claim_wait_expired.load(),
                "fixture did not hold a real stale compaction candidate");
        Require(log->Count("[compaction-returned-error]") == 1 &&
                log->Count("[tiering] alloc-out") == allocated_before + 1,
                "returned compaction failure restarted the whole job");
    }
    for (const auto& [file, bytes] : sources) Require(Read(file) == bytes, "failed operation changed source SSTs");
    if (mode != Mode::Coverage) {
        const auto wal_after = Read(wal);
        Require(wal_after.size() >= wal_before.size() &&
                std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
                "failed producer removed or changed acknowledged WAL prefix");
    }
    fault.owner->SetTestFault(nullptr, nullptr);
    pause.Release(); db.reset();
    Ok(DB::Open(options, path.string(), &db)); CheckModel(*db, model);
    Bytes value; Require(db->Get({}, "refused", &value).IsNotFound(), "rejected mutation replayed");
    Ok(db->Resume()); Ok(db->Close());
    Ok(independent->Close()); independent.reset();
    Ok(DB::Open(independent_options, (root / "independent").string(), &independent));
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "alive", "independent owner changed");
    Ok(independent->Close());
}
}
extern "C" void* __real_malloc(size_t);
extern "C" void* __wrap_malloc(size_t bytes) {
    auto* fault = allocation_fault.load();
    if (fault && fault->allocation && bytes != 0 &&
        axiom::current_io_retry_context == fault->owner && axiom::current_io_retry_job) {
        char name[16]{};
        // The actual sealed-shard snapshot allocation uses malloc below its
        // fixed 64 KiB mmap threshold. Match the existing executor owner, not
        // arbitrary native setup or the page writer's retryable mmap loop.
        unsigned expected = 0;
        if (::pthread_getname_np(::pthread_self(), name, sizeof(name)) == 0 &&
            !std::strcmp(name, "axiom-flsort") && fault->fired.compare_exchange_strong(expected, 1)) {
            errno = ENOMEM; return nullptr;
        }
    }
    return __real_malloc(bytes);
}
int main() {
    char pattern[] = "/tmp/axiom-result-error-XXXXXX";
    const char* made = ::mkdtemp(pattern); if (!made) return 1;
    const fs::path root(made);
    try {
        RunCase(root / "flush-allocation", Mode::FlushAllocation);
        RunCase(root / "flush-metadata", Mode::FlushMetadata);
        RunCase(root / "compaction-extents", Mode::CompactionExtent);
        RunCase(root / "coverage", Mode::Coverage);
        fs::remove_all(root);
        std::cout << "PASS checked producer results, terminal ownership, no whole-job retry and full reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << " fixture=" << root << '\n';
        return 1;
    }
}
