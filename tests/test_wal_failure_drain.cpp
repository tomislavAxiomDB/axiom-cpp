#include "database.h"
#include "axiom/write_batch.h"
#include "storage_io.h"
#include "wal.h"
#include "wal_write_pipeline.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct WalDurabilityTestPeer {
    static size_t RingBytes() { return Database::kWalRingCells * Database::kWalCellPayload; }
    static bool LastReservedUnpublished(Database& db) {
        const auto end = db.wal_ring_enq_.position.load(std::memory_order_acquire);
        return end && db.wal_ring_[(end - 1) & (Database::kWalRingCells - 1)].seq.load(std::memory_order_acquire) != end;
    }
    static bool Joined(Database& db) {
        if (db.wal_drain_thread_.joinable() || db.wal_sync_thread_.joinable() || db.wal_retire_thread_.joinable()) return false;
        for (const auto& thread : db.flush_threads_) if (thread.joinable()) return false;
        for (const auto& thread : db.compaction_threads_) if (thread.joinable()) return false;
        return db.wal_ring_deq_.position == db.wal_ring_enq_.position.load();
    }
    static uint64_t DurableBefore(Database& db) { return db.wal_durable_before_.load(); }
    static int Error(Database& db) { return db.wal_error_.load(); }
    static void QueueCompletion(Database& db, int fd, uint64_t end,
                                const std::shared_ptr<WalWritePipeline>& pipeline) {
        // An otherwise idle database has no newer frame for PrepareWalSync to
        // substitute. Submit a completion failure through the real worker so
        // both storage and ordinary-fd errno translation are exercised.
        {
            std::lock_guard<std::mutex> lock(db.wal_sync_mutex_);
            if (db.wal_sync_pending_ || db.wal_sync_busy_.load())
                throw std::runtime_error("completion fixture is not idle");
            db.wal_sync_fd_ = fd;
            db.wal_sync_mark_ = 1;
            db.wal_sync_append_end_ = end;
            db.wal_sync_pipeline_ = pipeline;
            db.wal_sync_before_ = db.wal_durable_before_.load() + 1;
            db.wal_sync_pending_ = true;
            db.wal_sync_busy_.store(true);
            db.wal_sync_requests_.fetch_add(1);
        }
        db.wal_sync_cv_.notify_one();
    }
};
}
namespace {
namespace fs = std::filesystem;
namespace io = axiom::storage;
using namespace axiom;
using namespace std::chrono_literals;
void Require(bool condition, const std::string& why) { if (!condition) throw std::runtime_error(why); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
enum class Mode { Off, DirectoryPartial, DirectoryObserve, Pool, CloseError };
std::atomic<Mode> mode{Mode::Off};
std::string directory_prefix;
std::atomic<int> physical_fd{-1};
std::atomic<off_t> data_begin{0}, held_offset{-1}, failed_offset{-1};
std::atomic<bool> held{false}, released{false}, failed{false}, fail_enabled{false};
std::atomic<unsigned> directory_step{0}, writes_after_error{0};
std::atomic<Database*> inspected_database{nullptr};
std::atomic<bool> failed_before_last_cell{false};
std::mutex hook_mutex;
std::condition_variable hook_changed;
void Release() {
    { std::lock_guard<std::mutex> lock(hook_mutex); released.store(true); }
    hook_changed.notify_all();
}
struct ReleaseHook { ~ReleaseHook() { Release(); mode.store(Mode::Off); } };
bool WalFd(int fd) {
    char link[64], name[4096]; std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const auto size = readlink(link, name, sizeof(name));
    if (size <= 0 || size == ssize_t(sizeof(name))) return false;
    const std::string_view path(name, size);
    return path.size() >= directory_prefix.size() + 8 &&
        path.compare(0, directory_prefix.size(), directory_prefix) == 0 &&
        path.compare(directory_prefix.size(), 4, "wal-") == 0 &&
        path.compare(path.size() - 4, 4, ".wal") == 0;
}
void Arm(const fs::path& directory, Mode next) {
    directory_prefix = directory.string() + '/';
    directory_step = 0; writes_after_error = 0; held_offset = failed_offset = -1;
    failed_before_last_cell = false;
    held = released = failed = fail_enabled = false; mode.store(next);
}
template<class Predicate> void Await(Predicate done, const char* why) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!done() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(done(), why);
}
std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary); Require(bool(input), "cannot read retained WAL");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
WALConfig WalConfig(const std::string& path) {
    WALConfig config; config.wal_file_path = path; config.max_bytes_threshold = 64u << 10;
    config.max_entries_threshold = 1; return config;
}
std::error_code Append(WAL& wal, uint64_t sequence, size_t bytes) {
    const std::string key = "key-" + std::to_string(sequence), value(bytes, 'v');
    return wal.AppendRaw(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                         reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence);
}
void MapBacking(const std::string& root) {
    const int anchor = io::open((root + "/anchor").c_str(), O_CREAT | O_RDWR | O_EXCL, 0644);
    Require(anchor >= 0 && io::write(anchor, "a", 1) == 1, "cannot create pool anchor");
    io::ReadExtent extent; Require(io::MapRead(anchor, 0, 1, extent), "cannot map pool anchor");
    physical_fd = extent.fd; data_begin = extent.offset;
    Require(io::close(anchor) == 0, "cannot close pool anchor");
}
void PartialBuffer(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "wal-partial.wal";
    WAL wal(WalConfig(path.string()));
    Arm(root, Mode::DirectoryPartial); ReleaseHook release;
    Require(Append(wal, 1, 200000).value() == EIO && failed.load(), "partial write did not fail");
    const auto bytes = Read(path);
    Require(wal.Flush().value() == EIO && wal.FlushRaw(false).value() == EIO, "failed buffer was retried by Flush");
    Require(wal.WriteFooter().value() == EIO, "failed stream accepted a footer");
    std::error_code rotation;
    Require(!wal.ReleasePipeline(&rotation) && rotation.value() == EIO, "failed stream rotated successfully");
    Require(wal.Close().value() == EIO && wal.Close().value() == EIO, "Close lost the original write error");
    Require(writes_after_error.load() == 0 && Read(path) == bytes, "Close replayed an ambiguous flat buffer");
}
void FinalDescriptorError(const fs::path& root) {
    fs::create_directories(root);
    WAL wal(WalConfig((root / "wal-close.wal").string()));
    Require(!Append(wal, 1, 100) && !wal.Flush(), "cannot create close-error stream");
    Arm(root, Mode::CloseError); ReleaseHook release;
    Require(wal.Close().value() == ENOSPC && wal.Close().value() == ENOSPC,
            "descriptor close error was hidden or not sticky");
}
void HandoffLifetime(const fs::path& root) {
    fs::create_directories(root);
    const auto backing = (root / "pool").string(), logical = (root / "logical").string();
    io::CreatePrewrittenFile(backing, 64ull << 20);
    io::Mount mount(logical, {io::Backend::PrewrittenFile, backing}); MapBacking(logical);
    const auto before = WAL::GetWritePipelineTotals().live_buffer_bytes;
    auto old_config = WalConfig(logical + "/wal-old.wal"); old_config.framed = true;
    auto next_config = WalConfig(logical + "/wal-next.wal"); next_config.framed = true;
    // Use the database's v3 stream: its detached tail is page aligned. A
    // legacy partial-page footer must take the storage node's exclusive write
    // lock, so it legitimately cannot settle while the held full block owns
    // that node's shared lock.
    auto old = std::make_unique<WAL>(old_config);
    auto next = std::make_unique<WAL>(next_config);
    std::future<std::error_code> close;
    Arm(logical, Mode::Pool); ReleaseHook release;
    Require(!Append(*old, 1, 140000), "old stream append failed before injection");
    Await([] { return held.load(); }, "old descriptor job did not reach hold");
    std::error_code error; auto pipeline = old->ReleasePipeline(&error);
    Require(!error && bool(pipeline), "pipeline handoff failed before injection");
    next->SetSparePipeline(pipeline);
    Await([&] { return pipeline->Outstanding() == 1; }, "old nonheld jobs did not settle");
    fail_enabled = true;
    const auto appended = Append(*next, 2, 140000);
    Require(!appended || appended.value() == EIO, "unexpected successor append status");
    Await([&] { return pipeline->Error().value() == EIO; }, "successor job did not fail");
    close = std::async(std::launch::async, [&] { return old->Close(); });
    Require(close.wait_for(100ms) == std::future_status::timeout,
            "handed-off descriptor closed while an accepted job still borrowed it");
    Release();
    Require(close.wait_for(5s) == std::future_status::ready && close.get().value() == EIO,
            "handed-off close did not drain then report failure");
    Require(next->Close().value() == EIO, "successor close hid pipeline error");
    old.reset(); next.reset(); pipeline.reset(); mode = Mode::Off;
    Require(WAL::GetWritePipelineTotals().live_buffer_bytes == before, "failed pipeline retained borrowed buffers");
}
DatabaseConfig NativeConfig(const std::string& path) {
    // The existing WAL durability LargeFrame correctness profile, unchanged.
    DatabaseConfig config; config.data_directory = path; config.record_format_version = kTypedRecordFormat;
    config.num_memtables = 2; config.adaptive_memtable_shards = false;
    config.max_memtable_size = config.max_adaptive_memtable_size = 16u << 20;
    config.memtable_pipeline_budget_bytes = 128u << 20;
    config.num_flush_threads = config.num_flush_sort_threads = config.num_compaction_threads = 2;
    config.merge_partitions = 2; config.k_l0 = config.k_general = 2;
    config.trlmap_bit_space_power = 12; config.malloc_trim_interval_ms = 0;
    return config;
}
std::error_code Shutdown(Database& db) {
    try { db.Shutdown(); return {}; }
    catch (const std::system_error& error) { return error.code(); }
}
void CompletionErrno(const fs::path& root, bool pool) {
    fs::create_directories(root);
    auto config = NativeConfig((root / "db").string());
    if (pool) {
        const auto backing = (root / "pool").string(); io::CreatePrewrittenFile(backing, 64ull << 20);
        config.storage = {io::Backend::PrewrittenFile, backing};
    }
    Database db(config);
    struct Descriptor {
        int value;
        ~Descriptor() { if (value >= 0) io::close(value); }
    } fd{io::open((fs::path(config.data_directory) / "completion").c_str(), O_CREAT | O_EXCL | O_RDWR, 0644)};
    Require(fd.value >= 0, "cannot open completion fixture descriptor");
    const std::string page(4096, 'c');
    Require(io::write(fd.value, page.data(), page.size()) == ssize_t(page.size()) && io::fsync(fd.value) == 0,
            "cannot prepare completion fixture prefix");
    auto pipeline = std::make_shared<WalWritePipeline>(fd.value);
    // Fault the completion's result, not fsync: the native callback must return
    // positive errno to storage, and the ordinary-fd branch must translate it.
    Require(pipeline->Remember(ENOSPC).value() == ENOSPC, "cannot inject completion error");
    Descriptor duplicate{io::dup(fd.value)};
    Require(duplicate.value >= 0, "cannot duplicate completion fixture descriptor");
    const auto before = WalDurabilityTestPeer::DurableBefore(db);
    WalDurabilityTestPeer::QueueCompletion(db, duplicate.value, pool ? 4096 : 0, pipeline);
    duplicate.value = -1; // request now owns the descriptor through completion
    Await([&] { return db.GetWalSyncTotals().completions == 1 && !db.GetWalSyncTotals().busy; },
          "failed completion did not finish");
    Require(WalDurabilityTestPeer::Error(db) == ENOSPC,
            "completion callback lost its positive errno convention");
    Require(WalDurabilityTestPeer::DurableBefore(db) == before,
            "failed completion advanced the durable prefix");
    WriteOptions sync; sync.sync = true; WriteBatch empty;
    Require(db.Write(sync, empty).IsIOError() && Shutdown(db).value() == ENOSPC,
            "completion failure did not remain sticky through barrier and close");
    Require(WalDurabilityTestPeer::Joined(db), "completion failure skipped shutdown joins");
}
void LargeAcceptedFrame(const fs::path& root, bool pool) {
    fs::create_directories(root);
    auto config = NativeConfig((root / "db").string());
    if (pool) {
        const auto backing = (root / "pool").string(); io::CreatePrewrittenFile(backing, 256ull << 20);
        config.storage = {io::Backend::PrewrittenFile, backing};
    }
    auto db = std::make_unique<Database>(config);
    if (pool) MapBacking(config.data_directory);
    WriteOptions sync; sync.sync = true;
    WriteBatch stable; Ok(stable.Put("stable", "durable-prefix")); Ok(db->Write(sync, stable));
    WriteBatch batch;
    for (unsigned i = 0; i < 40000; ++i) Ok(batch.Put("large-" + std::to_string(i), std::string(256, 'v')));
    Require(batch.ByteSize() > WalDurabilityTestPeer::RingBytes(), "fixture does not exceed ring capacity");
    std::future<Status> producer;
    std::future<std::error_code> close;
    Arm(config.data_directory, pool ? Mode::Pool : Mode::DirectoryPartial); ReleaseHook release;
    inspected_database = db.get();
    struct ClearInspection { ~ClearInspection() { inspected_database = nullptr; } } clear_inspection;
    fail_enabled = true;
    producer = std::async(std::launch::async, [&] { return db->Write(sync, batch); });
    Await([] { return failed.load(); }, "accepted WAL stream did not reach injected error");
    Require(failed_before_last_cell.load(), "failure was not inside a still-streaming reserved frame");
    Require(producer.wait_for(5s) == std::future_status::ready && producer.get().IsIOError(),
            "failed consumer stranded a producer with more cells than the ring");
    WriteBatch empty;
    Require(db->Write(sync, empty).IsIOError() && db->Write({}, stable).IsIOError(),
            "failed WAL acknowledged a later write/barrier");
    close = std::async(std::launch::async, [&] { return Shutdown(*db); });
    if (pool) Require(close.wait_for(100ms) == std::future_status::timeout,
                      "database close freed an accepted pool job before completion");
    Release();
    Require(close.wait_for(5s) == std::future_status::ready && close.get().value() == EIO,
            "failed close skipped joins or lost original error");
    Require(WalDurabilityTestPeer::Joined(*db) && Shutdown(*db).value() == EIO,
            "failed shutdown left ring cells/workers or changed repeated status");
    mode = Mode::Off; inspected_database = nullptr; db.reset();
    Database reopened(config); std::vector<uint8_t> found;
    Ok(reopened.Get({}, "stable", &found));
    Require(std::string(found.begin(), found.end()) == "durable-prefix", "reopen lost previously synced prefix");
    Require(reopened.Get({}, "large-0", &found).IsNotFound(), "incomplete large frame became visible after reopen");
    reopened.Shutdown();
}
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    const auto current = mode.load();
    if ((current == Mode::DirectoryPartial || current == Mode::DirectoryObserve) && WalFd(fd)) {
        if (current == Mode::DirectoryObserve) ++writes_after_error;
        else if (size >= 1024) {
            if (directory_step.fetch_add(1) == 0) return __real_write(fd, data, size / 2);
            if (auto* db = inspected_database.load())
                if (axiom::WalDurabilityTestPeer::LastReservedUnpublished(*db)) failed_before_last_cell = true;
            failed = true; mode = Mode::DirectoryObserve; errno = EIO; return -1;
        }
    }
    return __real_write(fd, data, size);
}
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    if (mode.load() == Mode::Pool && fd == physical_fd.load() && offset >= data_begin.load() && size == (64u << 10)) {
        off_t unset = -1;
        if (held_offset.compare_exchange_strong(unset, offset)) {
            held = true;
            std::unique_lock<std::mutex> lock(hook_mutex);
            hook_changed.wait(lock, [] { return released.load(); });
        } else if (fail_enabled.load()) {
            unset = -1; failed_offset.compare_exchange_strong(unset, offset);
            if (failed_offset.load() == offset) {
                if (auto* db = inspected_database.load())
                    if (axiom::WalDurabilityTestPeer::LastReservedUnpublished(*db)) failed_before_last_cell = true;
                failed = true; errno = EIO; return -1;
            }
        }
    }
    return __real_pwrite(fd, data, size, offset);
}
extern "C" int __real_close(int);
extern "C" int __wrap_close(int fd) {
    const bool inject = mode.load() == Mode::CloseError && WalFd(fd);
    const int result = __real_close(fd);
    if (inject) { mode = Mode::Off; errno = ENOSPC; return -1; }
    return result;
}
int main() {
    char pattern[] = "/tmp/axiom-wal-failure-drain-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        PartialBuffer(root / "partial"); FinalDescriptorError(root / "close");
        HandoffLifetime(root / "handoff");
        CompletionErrno(root / "completion-directory", false);
        CompletionErrno(root / "completion-pool", true);
        LargeAcceptedFrame(root / "large-directory", false);
        LargeAcceptedFrame(root / "large-pool", true);
        fs::remove_all(root); std::cout << "PASS WAL failure reclamation, sticky close and descriptor lifetime\n"; return 0;
    } catch (const std::exception& error) {
        Release(); mode = Mode::Off;
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
