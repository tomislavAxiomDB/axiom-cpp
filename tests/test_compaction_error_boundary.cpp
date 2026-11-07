#include "axiom/db.h"
#include "background_error_fixture.h"
#include "compaction.h"
#include "database.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
struct ScratchSyscalls {
    enum class Mode { ShortWrite, ReadError };
    const Mode mode;
    const std::string prefix;
    std::mutex mutex;
    bool fired = false, setup_failed = false;
    unsigned read_refusals = 0, writes_after_prefix = 0;
    dev_t device = 0;
    ino_t inode = 0;
    char target_path[4096]{};
    uint8_t accepted_byte = 0;
    explicit ScratchSyscalls(Mode kind, const std::filesystem::path& directory)
        : mode(kind), prefix(directory.string() + "/") {}
    bool Matches(int fd) const {
        struct stat info{};
        return inode && ::fstat(fd, &info) == 0 && info.st_dev == device && info.st_ino == inode;
    }
    bool SetTarget(const std::filesystem::path& path) {
        struct stat info{};
        if (::stat(path.c_str(), &info) != 0 || path.string().size() >= sizeof(target_path)) return false;
        device = info.st_dev; inode = info.st_ino;
        std::strcpy(target_path, path.c_str());
        return true;
    }
};
std::atomic<ScratchSyscalls*> scratch_syscalls{nullptr};
struct ScratchSyscallScope {
    explicit ScratchSyscallScope(ScratchSyscalls& fault) { scratch_syscalls.store(&fault); }
    ~ScratchSyscallScope() { scratch_syscalls.store(nullptr); }
};
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_read(int, void*, size_t);
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t bytes) {
    auto* fault = scratch_syscalls.load();
    if (!fault || fault->mode != ScratchSyscalls::Mode::ShortWrite)
        return __real_write(fd, data, bytes);
    std::lock_guard<std::mutex> lock(fault->mutex);
    if (fault->fired) {
        if (fault->Matches(fd)) ++fault->writes_after_prefix;
        return __real_write(fd, data, bytes);
    }
    char link[64], path[4096];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const auto size = ::readlink(link, path, sizeof(path));
    if (size <= 4 || static_cast<size_t>(size) >= sizeof(path)) return __real_write(fd, data, bytes);
    path[size] = '\0';
    if (std::strncmp(path, fault->prefix.data(), fault->prefix.size()) ||
        std::strcmp(path + size - 4, ".out") || !std::strstr(path, "-transfer-domain-") || bytes <= 1)
        return __real_write(fd, data, bytes);
    // Emulate a transport accepting exactly one byte of an O_DIRECT request.
    // Write that real prefix to the same inode through a buffered descriptor,
    // then advance the original descriptor by exactly the reported count.
    // This avoids relying on a particular filesystem's minimum direct-I/O
    // granularity; the native writer observes a real, precisely tracked prefix.
    const off_t offset = ::lseek(fd, 0, SEEK_CUR);
    const int buffered = ::open(path, O_WRONLY | O_CLOEXEC);
    const ssize_t written = buffered >= 0 && offset >= 0 ? ::pwrite(buffered, data, 1, offset) : -1;
    const int closed = buffered >= 0 ? ::close(buffered) : -1;
    if (written != 1 || closed != 0 || ::lseek(fd, offset + 1, SEEK_SET) != offset + 1 ||
        !fault->SetTarget(path)) {
        fault->setup_failed = true;
        if (axiom::current_io_retry_context) axiom::current_io_retry_context->BeginFailure(EIO);
        errno = EIO; return -1;
    }
    fault->accepted_byte = *static_cast<const uint8_t*>(data);
    fault->fired = true;
    return 1;
}
extern "C" ssize_t __wrap_read(int fd, void* data, size_t bytes) {
    auto* fault = scratch_syscalls.load();
    if (!fault || fault->mode != ScratchSyscalls::Mode::ReadError)
        return __real_read(fd, data, bytes);
    std::lock_guard<std::mutex> lock(fault->mutex);
    if (!fault->Matches(fd)) return __real_read(fd, data, bytes);
    ++fault->read_refusals;
    errno = EIO; return -1;
}

namespace axiom {
struct ShutdownTestPeer {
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
        }
    }
    static void Fault(DB& db, IoRetryContext::TestFault hook, void* argument) {
        Native(db).shutdown_io_.SetTestFault(hook, argument);
    }
    static bool CompleteL0(DB& db) { return Native(db).L0GenerationReadyOnDisk(); }
    static void DirectScratchCompaction(DB& db, bool ownerless = false,
                                       IoRetryContext::TestFault hook = nullptr,
                                       void* argument = nullptr) {
        auto& n = Native(db);
        // Automatic claims are paused and quiescent. This is the same direct
        // caller protocol used by the existing exact-resident correctness
        // fixture: no live readers and no fragment-publication callbacks.
        if (!n.manual_compaction_active_.load() || n.in_flight_compactions_.load() ||
            n.active_compaction_work_.load() || n.in_flight_flushes_.load())
            throw std::runtime_error("direct fixture still has a source producer");
        // End the optional governor's lifetime before the direct fixture
        // borrows the map; Close follows the injected terminal failure.
        n.trl_map_->StopLevelLoadWorkers();
        const auto runs = n.bucket_id_allocator_->GetCompleteRunsInTier(0);
        if (runs.size() != n.config_.k_l0)
            throw std::runtime_error("direct fixture has no full source cohort");
        int source_level = -1;
        for (const auto& level : n.trl_map_->GetLevelLayout()) {
            if (std::all_of(runs.begin(), runs.end(), [&](const auto& run) {
                    return run.id >= level.cfg.valueMin && run.id <= level.cfg.valueMax;
                })) source_level = static_cast<int>(level.levelIdx);
        }
        if (source_level < 0 || n.bucket_id_allocator_->NumTiers() < 3)
            throw std::runtime_error("direct fixture source routing level differs");
        std::vector<std::string> inputs;
        for (const auto& run : runs)
            inputs.push_back(BucketIdAllocator::BucketIdToString(run.id));
        std::optional<IoRetryJob> retry_job;
        if (!ownerless) retry_job.emplace(n.shutdown_io_);
        IoRetryScope scope(ownerless ? nullptr : &n.shutdown_io_,
                           retry_job ? &*retry_job : nullptr);
        std::error_code error;
        const auto allocated = [&](const std::string&) {
            if (ownerless) {
                if (!current_io_retry_context || current_io_retry_context == &n.shutdown_io_)
                    throw std::runtime_error("standalone compaction has no invocation-local owner");
                current_io_retry_context->SetTestFault(hook, argument);
            }
            return true;
        };
        try {
            const auto result = CompactRuns(n.config_.data_directory, inputs,
                n.bucket_id_allocator_.get(), n.config_.pages_before_flush,
                n.config_.chunk_num_pages, n.config_.zstd_compression_level,
                n.config_.align_small_records, n.trl_map_.get(), error,
                1, n.config_.k_general, nullptr, source_level, -1, allocated,
                n.config_.merge_partitions);
            (void)result;
            throw std::runtime_error("corrupt scratch unexpectedly committed");
        } catch (const IoShutdownError& failure) {
            // The direct API has returned its error after joining borrowers.
            // This fixture owns a paused real DB; hand that result back to its
            // owner for ordinary terminal Close and recovery verification.
            if (ownerless) {
                n.shutdown_io_.BeginFailure(failure.code().value());
            }
            n.NotifyShutdownIoFailure();
            throw;
        }
    }
    static bool DirectOutputRegistered(DB& db) {
        auto& n = Native(db);
        const auto outputs = n.bucket_id_allocator_->GetCompleteRunsInTier(1);
        if (outputs.size() != 1 || n.bucket_id_allocator_->GetCompleteRunsInTier(0).size() != n.config_.k_l0)
            return false;
        BucketMetadata output;
        return !output.load_from_disk(n.config_.data_directory,
            BucketIdAllocator::BucketIdToString(outputs.front().id)) && !output.sstable_ids.empty();
    }
    static int Error(DB& db) { return Native(db).shutdown_io_.error(); }
    static std::string CurrentWal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_);
        return native.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& n = Native(db);
        if (!n.shutdown_complete_.load() || n.in_flight_compactions_.load() ||
            n.in_flight_flushes_.load() || n.active_compaction_work_.load() ||
            n.shutdown_io_.retrying_requests()) return false;
        for (const auto& worker : n.flush_threads_) if (worker.joinable()) return false;
        for (const auto& worker : n.compaction_threads_) if (worker.joinable()) return false;
        return !n.wal_drain_thread_.joinable() && !n.wal_sync_thread_.joinable() &&
            !n.wal_retire_thread_.joinable() && !n.memtable_prepare_thread_.joinable();
    }
};
}
namespace {
using namespace axiom;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Model = std::map<std::string, std::string>;
void Require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void ExactError(const Status& status, int error) {
    Require(status.IsIOError() && status.message() == std::error_code(error, std::system_category()).message(),
            "compaction did not preserve the concrete failure errno");
}
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read retained authority " + path.string());
    return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>{});
}
std::map<fs::path, Bytes> Sources(const fs::path& path) {
    std::map<fs::path, Bytes> result;
    for (const auto& file : fs::directory_iterator(path))
        if (file.is_regular_file() && file.path().extension() == ".sst")
            result.emplace(file.path(), Read(file.path()));
    return result;
}
std::string Key(unsigned i) { char key[32]; std::snprintf(key, sizeof(key), "key-%06u", i); return key; }
void AddRound(DB& db, unsigned round, unsigned rows, bool many_pages, Model& model) {
    for (unsigned i = 0; i < rows; ++i) {
        const auto key = Key(i);
        const auto value = i % 7 == 0 ? std::string() :
            std::string(many_pages ? 512 : 24, static_cast<char>('a' + (i + round) % 26));
        Ok(db.Put({}, key, value)); model[key] = value;
        if (i % 5 == 0) { Ok(db.Delete({}, key)); model.erase(key); }
    }
    Ok(db.SyncWAL()); Ok(db.Flush());
}
void CheckModel(DB& db, const Model& model, unsigned rows) {
    for (unsigned i = 0; i < rows; ++i) {
        Bytes value; const auto status = db.Get({}, Key(i), &value);
        const auto expected = model.find(Key(i));
        if (expected == model.end()) Require(status.IsNotFound(), "deleted key reappeared");
        else { Ok(status); Require(std::string(value.begin(), value.end()) == expected->second, "reopened value changed"); }
    }
    Model actual;
    auto iterator = db.NewIterator(); Require(static_cast<bool>(iterator), "iterator allocation failed");
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(std::string(iterator->key().view()), std::string(iterator->value().view()));
    Ok(iterator->status()); Require(actual == model, "reopened iterator/model mismatch");
}
struct Fault {
    const char* site;
    int error;
    std::atomic<unsigned> fired{0}, serial{0}, parallel{0};
    static int Hook(void* argument, const char* site) {
        auto& self = *static_cast<Fault*>(argument);
        if (!std::strcmp(site, "compaction-range-unpartitioned")) self.serial.fetch_add(1);
        if (!std::strcmp(site, "compaction-range-partitioned")) self.parallel.fetch_add(1);
        if (std::strcmp(site, self.site)) return 0;
        self.fired.fetch_add(1, std::memory_order_release);
        return self.error;
    }
};
struct ScratchFault {
    enum class Kind { Header, Truncated, ReadError };
    fs::path directory;
    DB* db = nullptr;
    Kind kind = Kind::Header;
    ScratchSyscalls* syscalls = nullptr;
    bool registered = false, fired = false, failed = false;
    static int Hook(void* argument, const char* site) noexcept {
        auto& self = *static_cast<ScratchFault*>(argument);
        if (std::strcmp(site, "compaction-provenance-ready") || self.fired || self.failed) return 0;
        // The notification follows producer joins and precedes any provenance
        // consumer. Damage actual persisted bytes, not the parsed header or
        // returned status. All source/committed output SSTs remain untouched.
        try {
            self.registered = self.db && ShutdownTestPeer::DirectOutputRegistered(*self.db);
            if (!self.registered) { self.failed = true; return 0; }
            for (const auto& file : fs::directory_iterator(self.directory)) {
                if (file.path().extension() != ".out" ||
                    file.path().filename().string().find("-transfer-domain-") == std::string::npos ||
                    file.file_size() == 0) continue;
                if (self.kind == Kind::Truncated) {
                    // Remove one required aligned block. Small domains have
                    // just one block, so this may produce an empty file; the
                    // persisted record count still requires that exact read.
                    // Keep the shared correctness geometry unchanged.
                    const auto bytes = file.file_size();
                    if (bytes < 4096 || bytes % 4096) { self.failed = true; return 0; }
                    self.fired = ::truncate(file.path().c_str(), bytes - 4096) == 0;
                    self.failed = !self.fired;
                    return 0;
                }
                if (self.kind == Kind::ReadError) {
                    if (!self.syscalls) { self.failed = true; return 0; }
                    std::lock_guard<std::mutex> lock(self.syscalls->mutex);
                    self.fired = self.syscalls->SetTarget(file.path());
                    self.failed = !self.fired;
                    return 0;
                }
                const int fd = ::open(file.path().c_str(), O_WRONLY | O_CLOEXEC);
                if (fd < 0) { self.failed = true; return 0; }
                const unsigned char invalid_magic[8]{};
                const auto written = ::pwrite(fd, invalid_magic, sizeof(invalid_magic), 0);
                const int closed = ::close(fd);
                self.fired = written == static_cast<ssize_t>(sizeof(invalid_magic)) && closed == 0;
                self.failed = !self.fired;
                return 0;
            }
            self.failed = true;
        } catch (...) { self.failed = true; }
        return 0;
    }
};
struct OwnerlessFault {
    std::atomic<unsigned> ranges{0}, allocations{0}, writes_refused{0};
    std::atomic<bool> wait_expired{false};
    static int Hook(void* argument, const char* site) noexcept {
        auto& self = *static_cast<OwnerlessFault*>(argument);
        if (!std::strcmp(site, "compaction-range-partitioned")) self.ranges.fetch_add(1);
        if (!std::strcmp(site, "async-pwrite")) {
            self.writes_refused.fetch_add(1, std::memory_order_release);
            return EIO;
        }
        if (std::strcmp(site, "cmp-page-buffer-allocation") || self.allocations.fetch_add(1) != 0)
            return 0;
        // Hold one actual range until its sibling owns a queued write that
        // is retrying. The subsequent ENOMEM must wake that retained writer;
        // without an invocation owner the join cannot finish.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!self.writes_refused.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= until) {
                self.wait_expired.store(true); break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ENOMEM;
    }
};
void OwnerlessCase(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db";
    OwnerlessFault fault;
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    ShutdownTestPeer::Pause(*db, true);
    Model model;
    AddRound(*db, 0, 128, true, model); AddRound(*db, 1, 128, true, model);
    const auto sources = Sources(path);
    bool rejected = false;
    try { ShutdownTestPeer::DirectScratchCompaction(*db, true, &OwnerlessFault::Hook, &fault); }
    catch (const IoShutdownError& error) { rejected = error.code().value() == ENOMEM; }
    Require(rejected && fault.ranges.load() == 1 && fault.allocations.load() >= 2 &&
            fault.writes_refused.load() > 0 && !fault.wait_expired.load(),
            "standalone range failure did not drain its sibling retained write");
    Require(current_io_retry_context == nullptr, "standalone invocation leaked its borrowed context");
    ExactError(db->Resume(), ENOMEM);
    ShutdownTestPeer::Pause(*db, false); ExactError(db->Close(), ENOMEM);
    Require(ShutdownTestPeer::Joined(*db), "standalone caller left native fixture workers live");
    for (const auto& [file, bytes] : sources)
        Require(Read(file) == bytes, "standalone failure changed source SST authority");
    db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    CheckModel(*db, model, 128); Ok(db->Close());
}
void ScratchCase(const fs::path& root, ScratchFault::Kind kind = ScratchFault::Kind::Header) {
    fs::create_directories(root);
    const auto path = root / "db";
    auto options = background_fixture::Options();
    options.abort_on_invariant_violation = true; // corrupt scratch is not an opt-in invariant abort
    ScratchFault fault{path};
    ScratchSyscalls syscalls(ScratchSyscalls::Mode::ReadError, path);
    fault.kind = kind;
    fault.syscalls = &syscalls;
    std::unique_ptr<DB> db;
    Ok(DB::Open(options, path.string(), &db));
    fault.db = db.get();
    ShutdownTestPeer::Pause(*db, true);
    Model model;
    AddRound(*db, 0, 128, true, model); AddRound(*db, 1, 128, true, model);
    const auto sources = Sources(path);
    Require(sources.size() >= 2, "scratch fixture has no physical source pair");
    ShutdownTestPeer::Fault(*db, &ScratchFault::Hook, &fault);
    bool rejected = false;
    const int expected_error = kind == ScratchFault::Kind::ReadError ? EIO : EILSEQ;
    {
        ScratchSyscallScope scope(syscalls);
        try { ShutdownTestPeer::DirectScratchCompaction(*db); }
        catch (const IoShutdownError& error) { rejected = error.code().value() == expected_error; }
    }
    Require(fault.registered && fault.fired && !fault.failed && rejected,
            "registered direct scratch error missed its typed boundary");
    if (kind == ScratchFault::Kind::ReadError)
        Require(syscalls.read_refusals == 1, "scratch read refusal was lost or replayed");
    const auto expected = Status::FromError(std::error_code(expected_error, std::system_category()));
    const auto exact = [&](const Status& status) {
        return status.code() == expected.code() && status.message() == expected.message();
    };
    Require(ShutdownTestPeer::Error(*db) == expected_error && exact(db->Resume()) &&
            exact(db->Put({}, "refused", "x")), "scratch error did not remain terminal");
    ShutdownTestPeer::Pause(*db, false);
    Require(exact(db->Close()), "scratch Close lost its terminal error");
    Require(ShutdownTestPeer::Joined(*db), "scratch failure retained accepted workers");
    for (const auto& [file, bytes] : sources)
        Require(Read(file) == bytes, "scratch failure changed original SST authority");
    ShutdownTestPeer::Fault(*db, nullptr, nullptr);
    db.reset();
    Ok(DB::Open(options, path.string(), &db)); CheckModel(*db, model, 128);
    Bytes value; Require(db->Get({}, "refused", &value).IsNotFound(), "scratch-refused write replayed");
    Ok(db->Put({}, "post-reopen", "accepted")); Ok(db->Close());
}
void ShortScratchWriteCase(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db";
    auto options = background_fixture::Options(); options.abort_on_invariant_violation = true;
    ScratchSyscalls fault(ScratchSyscalls::Mode::ShortWrite, path);
    std::unique_ptr<DB> db;
    Ok(DB::Open(options, path.string(), &db)); ShutdownTestPeer::Pause(*db, true);
    Model model;
    AddRound(*db, 0, 128, true, model); AddRound(*db, 1, 128, true, model);
    const auto sources = Sources(path);
    bool rejected = false;
    {
        ScratchSyscallScope scope(fault);
        try { ShutdownTestPeer::DirectScratchCompaction(*db); }
        catch (const IoShutdownError& error) { rejected = error.code().value() == EIO; }
    }
    Require(rejected && fault.fired && !fault.setup_failed && fault.writes_after_prefix == 0,
            "unaligned scratch write was aborted, continued or replayed");
    Require(Read(fault.target_path) == Bytes{fault.accepted_byte},
            "scratch fixture did not retain its exact accepted byte prefix");
    ExactError(db->Resume(), EIO); ExactError(db->Put({}, "refused", "x"), EIO);
    ShutdownTestPeer::Pause(*db, false); ExactError(db->Close(), EIO);
    Require(ShutdownTestPeer::Joined(*db), "short scratch write left accepted owners live");
    for (const auto& [file, bytes] : sources)
        Require(Read(file) == bytes, "short scratch write changed source authority");
    db.reset(); Ok(DB::Open(options, path.string(), &db)); CheckModel(*db, model, 128);
    Bytes value; Require(db->Get({}, "refused", &value).IsNotFound(), "short-write-refused mutation replayed");
    Ok(db->Close());
}
void RunCase(const fs::path& root, const char* site, int error, bool many_pages) {
    fs::create_directories(root);
    const auto path = root / "db";
    // Only the data shape varies. Both branches retain the exact shared small
    // correctness geometry, including two configured merge partitions.
    auto options = background_fixture::Options();
    options.abort_on_invariant_violation = many_pages;
    Fault fault{site, error}; // outlives every DB worker, including exceptional cleanup
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(options, (root / "independent").string(), &independent));
    struct Pause {
        DB& db; bool active = true;
        explicit Pause(DB& database) : db(database) { ShutdownTestPeer::Pause(db, true); }
        void Release() { if (active) { active = false; ShutdownTestPeer::Pause(db, false); } }
        ~Pause() { Release(); }
    } pause(*db);
    const unsigned rows = many_pages ? 128 : 8;
    Model model;
    AddRound(*db, 0, rows, many_pages, model);
    AddRound(*db, 1, rows, many_pages, model);
    Require(ShutdownTestPeer::CompleteL0(*db), "fixture has no completed two-run cohort");
    Ok(db->Put({}, "wal-retained", "acknowledged-unflushed"));
    model["wal-retained"] = "acknowledged-unflushed";
    Ok(db->SyncWAL());
    const auto sources = Sources(path);
    Require(sources.size() >= 2, "fixture has no committed physical source pair");
    const fs::path wal = ShutdownTestPeer::CurrentWal(*db);
    const Bytes wal_before = Read(wal);
    ShutdownTestPeer::Fault(*db, &Fault::Hook, &fault);
    pause.Release();
    background_fixture::Wait([&] { return ShutdownTestPeer::Error(*db) == error; },
        "automatic compaction did not retain the checked error");
    Require(fault.fired.load() > 0, "compaction error hook was not reached");
    Require(many_pages ? fault.parallel.load() > 0 && fault.serial.load() == 0
                       : fault.serial.load() > 0 && fault.parallel.load() == 0,
            "fixture did not reach its intended range execution branch");
    ExactError(db->Resume(), error); ExactError(db->Put({}, "refused", "x"), error);
    Ok(independent->Put({}, "independent", "survives"));
    Ok(independent->SyncWAL()); Ok(independent->Flush());
    ExactError(db->Close(), error); ExactError(db->Close(), error);
    Require(ShutdownTestPeer::Joined(*db), "terminal compaction retained accepted workers");
    for (const auto& [file, bytes] : sources)
        Require(Read(file) == bytes, "failed compaction retired or changed source SST authority");
    const auto wal_after = Read(wal);
    Require(wal_after.size() >= wal_before.size() &&
            std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "failed compaction changed acknowledged WAL prefix");
    ShutdownTestPeer::Fault(*db, nullptr, nullptr);
    db.reset();
    Ok(DB::Open(options, path.string(), &db)); CheckModel(*db, model, rows);
    Bytes value; Require(db->Get({}, "refused", &value).IsNotFound(), "refused write replayed");
    Ok(db->Resume()); Ok(db->Put({}, "post-reopen", "accepted")); Ok(db->Close());
    Ok(independent->Close()); independent.reset();
    Ok(DB::Open(options, (root / "independent").string(), &independent));
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "survives", "independent owner changed");
    Ok(independent->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-compaction-boundary-XXXXXX";
    const char* made = ::mkdtemp(pattern); if (!made) return 1;
    const fs::path root(made);
    try {
        for (bool many_pages : {false, true}) {
            const auto branch = root / (many_pages ? "partitioned" : "serial");
            RunCase(branch / "allocation", "cmp-page-buffer-allocation", ENOMEM, many_pages);
            RunCase(branch / "retirement", "compaction-source-retirement", EIO, many_pages);
            RunCase(branch / "commit-point", "compaction-source-commit-point", EACCES, many_pages);
        }
        ScratchCase(root / "scratch-corruption");
        ScratchCase(root / "scratch-truncated", ScratchFault::Kind::Truncated);
        ScratchCase(root / "scratch-read-error", ScratchFault::Kind::ReadError);
        ShortScratchWriteCase(root / "scratch-short-write");
        OwnerlessCase(root / "ownerless-retained-write");
        fs::remove_all(root);
        std::cout << "PASS compaction error boundaries, joined owners, retained authority and full reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
