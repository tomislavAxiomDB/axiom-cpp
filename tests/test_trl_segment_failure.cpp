#include "axiom/db.h"
#include "background_error_fixture.h"
#include "database.h"
#include "flush.h"
#include "flush_sort_executor.h"
#include "sorted_run_reader.h"
#include "trl_map.h"
#include "trl_segment_io.h"
#include "wal_frame.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <zstd.h>
#include <zstd_errors.h>

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using Bytes = std::vector<uint8_t>;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
void Ok(const Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
void Exact(const Status& status, int error) {
    const auto expected = Status::FromError({error, std::system_category()});
    Require(status.code() == expected.code() && status.message() == expected.message(),
            "segment failure lost its concrete error/status");
}
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read " + path.string());
    return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>{});
}
bool PathMatches(int fd, const std::string& prefix, const char* suffix) {
    char link[64], path[4096];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const auto size = ::readlink(link, path, sizeof(path));
    const auto tail = std::strlen(suffix);
    return size >= 0 && static_cast<size_t>(size) >= prefix.size() &&
        static_cast<size_t>(size) >= tail && static_cast<size_t>(size) < sizeof(path) &&
        !std::memcmp(path, prefix.data(), prefix.size()) &&
        !std::memcmp(path + size - tail, suffix, tail);
}
enum class Mode { BoundOverflow, BoundZero, CodecMemory, CodecInvariant, WriteBug, Rewrite };
struct Fault;
std::atomic<Fault*> active_fault{nullptr};
thread_local Fault* codec_armed = nullptr;
struct Fault {
    const Mode mode;
    const std::string prefix;
    IoRetryContext* expected_owner = nullptr;
    IoRetryJob* expected_job = nullptr;
    bool require_job = false;
    bool hold_sibling = false;
    std::atomic<bool> released{false}, wrong_owner{false}, wait_expired{false}, setup_failed{false};
    std::atomic<unsigned> fired{0}, taken{0}, serial{0}, parallel{0}, refused{0}, other_writes{0};
    std::atomic<unsigned> trl_writes{0}, trl_syncs{0}, rejected_fd_closed{0};
    std::atomic<int> rejected_fd{-1};
    std::mutex mutex;
    dev_t held_device = 0;
    ino_t held_inode = 0;
    Fault(Mode selected, const fs::path& directory) : mode(selected), prefix(directory.string() + "/") {}
    static int Hook(void* argument, const char* site) {
        auto& self = *static_cast<Fault*>(argument);
        if (!std::strcmp(site, "compaction-range-unpartitioned")) ++self.serial;
        if (!std::strcmp(site, "compaction-range-partitioned")) ++self.parallel;
        if (std::strcmp(site, "trl-witness-taken")) return 0;
        ++self.taken;
        if (current_io_retry_context != self.expected_owner ||
            (self.require_job ? current_io_retry_job == nullptr :
                               current_io_retry_job != self.expected_job)) self.wrong_owner = true;
        codec_armed = &self;
        return 0;
    }
    void AwaitSibling() {
        if (!hold_sibling) return;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!refused.load() || !current_io_retry_context ||
               !current_io_retry_context->retrying_requests()) {
            if (std::chrono::steady_clock::now() >= until) { wait_expired = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    bool RefuseSst(int fd) {
        if (!hold_sibling || released.load() || !PathMatches(fd, prefix, ".sst")) return false;
        struct stat info{};
        if (::fstat(fd, &info)) { setup_failed = true; return false; }
        std::lock_guard<std::mutex> lock(mutex);
        if (!held_inode) { held_device = info.st_dev; held_inode = info.st_ino; }
        if (info.st_dev != held_device || info.st_ino != held_inode) { ++other_writes; return false; }
        ++refused;
        return true;
    }
};
struct Observe {
    explicit Observe(Fault& fault) { Require(active_fault.exchange(&fault) == nullptr, "nested fault observer"); }
    ~Observe() { active_fault = nullptr; codec_armed = nullptr; }
};
size_t Encoded(ZSTD_ErrorCode code) { return size_t{0} - static_cast<size_t>(code); }
}

extern "C" size_t __real_ZSTD_compressBound(size_t);
extern "C" size_t __real_ZSTD_compress(void*, size_t, const void*, size_t, int);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" int __real_fsync(int);
extern "C" int __real_close(int);
extern "C" size_t __wrap_ZSTD_compressBound(size_t size) {
    auto* fault = active_fault.load();
    if (fault && codec_armed == fault &&
        (fault->mode == Mode::BoundOverflow || fault->mode == Mode::BoundZero)) {
        codec_armed = nullptr; ++fault->fired; fault->AwaitSibling();
        return fault->mode == Mode::BoundZero ? 0 : Encoded(ZSTD_error_srcSize_wrong);
    }
    return __real_ZSTD_compressBound(size);
}
extern "C" size_t __wrap_ZSTD_compress(void* dst, size_t cap, const void* src, size_t size, int level) {
    auto* fault = active_fault.load();
    const bool armed = fault && codec_armed == fault;
    codec_armed = nullptr;
    if (armed && (fault->mode == Mode::CodecMemory || fault->mode == Mode::CodecInvariant)) {
        ++fault->fired; fault->AwaitSibling();
        return Encoded(fault->mode == Mode::CodecMemory ? ZSTD_error_memory_allocation :
                                                       ZSTD_error_dstSize_tooSmall);
    }
    return __real_ZSTD_compress(dst, cap, src, size, level);
}
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    auto* fault = active_fault.load();
    if (fault && PathMatches(fd, fault->prefix, ".trl")) {
        ++fault->trl_writes;
        if (fault->mode == Mode::WriteBug) {
            ++fault->fired; fault->AwaitSibling(); fault->rejected_fd = fd;
            errno = EBADF; return -1;
        }
    }
    return __real_write(fd, data, size);
}
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    auto* fault = active_fault.load();
    if (fault && fault->RefuseSst(fd)) { errno = EIO; return -1; }
    return __real_pwrite(fd, data, size, offset);
}
extern "C" int __wrap_fsync(int fd) {
    auto* fault = active_fault.load();
    if (fault && PathMatches(fd, fault->prefix, ".trl")) {
        ++fault->trl_syncs;
        if (fault->mode == Mode::Rewrite && fault->fired.fetch_add(1) == 0) {
            // Emulate discarded buffered contents, not just an error return.
            // Only a complete truncate/write retry can reconstruct the frame.
            if (::ftruncate(fd, 0)) fault->setup_failed = true;
            errno = EIO; return -1;
        }
    }
    return __real_fsync(fd);
}
extern "C" int __wrap_close(int fd) {
    auto* fault = active_fault.load();
    int expected = fd;
    if (fault && fault->rejected_fd.compare_exchange_strong(expected, -1)) ++fault->rejected_fd_closed;
    return __real_close(fd);
}

namespace axiom {
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static void Pause(DB& db, bool pause) {
        auto& n = Native(db);
        { std::lock_guard<std::mutex> lock(n.compacting_mutex_); n.manual_compaction_active_.store(pause); }
        n.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(n.compaction_cv_mutex_);
            n.compaction_cv_.wait(lock, [&] { return n.CompactionQuiescent(); });
        }
    }
    static bool CompleteL0(DB& db) { return Native(db).L0GenerationReadyOnDisk(); }
    static std::string CurrentWal(DB& db) {
        auto& n = Native(db); std::lock_guard<std::mutex> lock(n.wal_mutex_);
        return n.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& n = Native(db);
        if (!n.shutdown_complete_.load() || n.in_flight_compactions_.load() ||
            n.in_flight_flushes_.load() || n.active_compaction_work_.load() ||
            n.shutdown_io_.retrying_requests()) return false;
        for (const auto& t : n.flush_threads_) if (t.joinable()) return false;
        for (const auto& t : n.compaction_threads_) if (t.joinable()) return false;
        return !n.wal_drain_thread_.joinable() && !n.wal_sync_thread_.joinable() &&
            !n.wal_retire_thread_.joinable() && !n.memtable_prepare_thread_.joinable() &&
            n.memtable_budget_->GetSnapshot().reserved_bytes == 0;
    }
};
}
namespace {
std::unique_ptr<TRLMap> Map(IoRetryContext* owner) {
    return std::make_unique<TRLMap>(1u << 17, 16, 8, 1, "", false, 0.0, 0, 0,
                                    DiagnosticContext{}, owner);
}
void AddWitness(TRLMap& map, const char* segment) {
    const uint64_t hashes[] = {0x123456789abcdef0ull, 0x534257168907abceull, 0xfedcba9876543210ull};
    map.AppendHashesToSegment(hashes, 3, segment);
}
Bytes Decode(const fs::path& path) {
    const auto compressed = Read(path);
    Require(!compressed.empty(), "zero-byte witness is not a valid empty frame");
    const auto size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
    Require(size != ZSTD_CONTENTSIZE_ERROR && size != ZSTD_CONTENTSIZE_UNKNOWN && size < (1u << 20),
            "invalid witness frame extent");
    Bytes raw(static_cast<size_t>(size)); uint8_t empty = 0;
    const auto decoded = ZSTD_decompress(raw.empty() ? &empty : raw.data(), raw.size(),
                                         compressed.data(), compressed.size());
    Require(!ZSTD_isError(decoded) && decoded == raw.size(), "witness frame did not decode completely");
    return raw;
}
void DirectFailures(const fs::path& root) {
    unsigned ordinal = 0;
    for (Mode mode : {Mode::BoundOverflow, Mode::BoundZero, Mode::CodecMemory, Mode::CodecInvariant, Mode::WriteBug}) {
        const auto path = root / std::to_string(ordinal++); fs::create_directories(path);
        const int expected = mode == Mode::BoundOverflow ? EOVERFLOW :
                             mode == Mode::CodecMemory ? ENOMEM : EILSEQ;
        IoRetryContext owner, foreign, invocation;
        // Resource errors must remain reported errors even when invariant abort is enabled.
        owner.SetAbortOnInvariantViolation(expected != EILSEQ);
        Fault fault(mode, path); fault.expected_owner = &owner;
        owner.SetTestFault(&Fault::Hook, &fault);
        IoRetryJob foreign_job(foreign);
        auto routes = Map(&owner); AddWitness(*routes, "segment");
        Observe observe(fault);
        bool rejected = false;
        {
            IoRetryScope ambient(&foreign, &foreign_job);
            try { std::error_code error; WriteSstableTrlSegment(routes.get(), path.string(), "segment", 3, error, &invocation); }
            catch (const IoShutdownError& failure) { rejected = failure.code().value() == expected; }
            Require(current_io_retry_context == &foreign && current_io_retry_job == &foreign_job,
                    "segment call did not restore foreign ambient scope");
        }
        Require(rejected && fault.fired == 1 && fault.taken == 1 && !fault.wrong_owner,
                "real codec/write refusal did not traverse the detached-witness boundary");
        Require(owner.error() == expected && invocation.error() == expected && !foreign.closing() &&
                    !foreign.background_error(), "segment failure poisoned the wrong owner or missed explicit invocation");
        Require(routes->TakeSstableSegment("segment").empty(), "failed witness was reattached for unsafe whole-job replay");
        if (mode == Mode::WriteBug) Require(fault.rejected_fd_closed == 1, "bug-class write did not close its owned FD");
        foreign_job.Complete();
    }
    // An unbound map gets a local owner, even when an unrelated DB is ambient.
    const auto path = root / "unbound"; fs::create_directories(path);
    IoRetryContext foreign; IoRetryJob job(foreign); auto routes = Map(nullptr);
    Fault fault(Mode::WriteBug, path); Observe observe(fault); AddWitness(*routes, "segment");
    IoRetryScope ambient(&foreign, &job); bool rejected = false; std::error_code error;
    try { WriteSstableTrlSegment(routes.get(), path.string(), "segment", 3, error); }
    catch (const IoShutdownError& failure) { rejected = failure.code().value() == EILSEQ; }
    Require(rejected && !foreign.closing() && !foreign.background_error() && fault.rejected_fd_closed == 1,
            "unbound witness adopted a foreign ambient owner");
    Require(WriteSstableTrlSegment(nullptr, path.string(), "noop", 3, error, &foreign) && !foreign.closing(),
            "null map changed owner state");
    job.Complete();
}
void RewriteAndEmpty(const fs::path& root) {
    fs::create_directories(root);
    IoRetryContext owner; IoRetryJob job(owner);
    Fault fault(Mode::Rewrite, root); fault.expected_owner = &owner; fault.expected_job = &job;
    owner.SetTestFault(&Fault::Hook, &fault); auto routes = Map(&owner);
    AddWitness(*routes, "expected"); const auto expected = routes->TakeSstableSegment("expected");
    AddWitness(*routes, "segment");
    {
        Observe observe(fault); IoRetryScope scope(&owner, &job); std::error_code error;
        Require(WriteSstableTrlSegment(routes.get(), root.string(), "segment", 3, error) && !error,
                "complete buffered witness rewrite failed");
    }
    Require(!fault.setup_failed && !fault.wrong_owner && fault.trl_writes >= 2 && fault.trl_syncs >= 2,
            "lost contents were not rewritten before the second barrier");
    const auto decoded = Decode(root / "segment.trl");
    Require(std::equal(expected.begin(), expected.end(), decoded.begin(), decoded.end()),
            "complete rewrite changed detached witness bytes");
    Require(!owner.error() && owner.background_error() == EIO && owner.failed_background_jobs() == 1,
            "retry did not preserve its matching background job");
    job.Complete(); Require(owner.Resume() == IoRetryContext::ResumeResult::kReady, "safe rewrite job cannot resume");
    owner.SetTestFault(nullptr, nullptr);
    std::error_code error;
    Require(WriteSstableTrlSegment(routes.get(), root.string(), "empty", 3, error) &&
                Decode(root / "empty.trl").empty(), "empty witness did not persist a valid empty frame");
}
struct Pause {
    DB& db; bool active = true;
    explicit Pause(DB& value) : db(value) { ShutdownTestPeer::Pause(db, true); }
    void Release() { if (active) { active = false; ShutdownTestPeer::Pause(db, false); } }
    ~Pause() { Release(); }
};
std::string Key(unsigned i) { char key[32]; std::snprintf(key, sizeof(key), "key-%06u", i); return key; }
void AddRound(DB& db, unsigned round, unsigned rows, bool many_pages, Model& model) {
    for (unsigned i = 0; i < rows; ++i) {
        const auto key = Key(i);
        const auto value = i % 7 == 0 ? std::string{} :
            std::string(many_pages ? 512 : 24, static_cast<char>('a' + (i + round) % 26));
        Ok(db.Put({}, key, value)); model[key] = value;
        if (i % 5 == 0) { Ok(db.Delete({}, key)); model.erase(key); }
    }
    Ok(db.SyncWAL());
}
void CheckModel(DB& db, const Model& model, unsigned rows) {
    for (unsigned i = 0; i < rows; ++i) {
        Bytes value; const auto status = db.Get({}, Key(i), &value); const auto expected = model.find(Key(i));
        if (expected == model.end()) Require(status.IsNotFound(), "deleted key reappeared");
        else { Ok(status); Require(std::string(value.begin(), value.end()) == expected->second, "reopened value changed"); }
    }
    Model actual; auto iterator = db.NewIterator(); Require(bool(iterator), "iterator allocation failed");
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(std::string(iterator->key().view()), std::string(iterator->value().view()));
    Ok(iterator->status()); Require(actual == model, "reopened full model mismatch");
}
std::set<fs::path> Markers(const fs::path& path) {
    std::set<fs::path> result;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".rmeta" || file.path().extension() == ".rmanifest")
            result.insert(file.path());
    return result;
}
void NativeCase(const fs::path& root, bool compaction, bool many_pages) {
    fs::create_directories(root); const auto path = root / "db";
    auto options = background_fixture::Options(); options.abort_on_invariant_violation = true;
    Fault fault(Mode::CodecMemory, path); // outlives every borrowed worker/hook
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(options, (root / "independent").string(), &independent));
    Pause pause(*db); Model model; const unsigned rows = many_pages ? 128 : 8;
    AddRound(*db, 0, rows, many_pages, model); Ok(db->Flush());
    AddRound(*db, 1, rows, many_pages, model);
    if (compaction) { Ok(db->Flush()); Require(ShutdownTestPeer::CompleteL0(*db), "no complete compaction cohort"); }
    Ok(db->Put({}, "wal-retained", "acknowledged-unflushed")); model["wal-retained"] = "acknowledged-unflushed";
    Ok(db->SyncWAL());
    std::map<fs::path, Bytes> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.is_regular_file() && file.path().extension() == ".sst") sources.emplace(file.path(), Read(file.path()));
    Require(!sources.empty(), "no committed source authority");
    const auto markers = Markers(path);
    const fs::path wal = ShutdownTestPeer::CurrentWal(*db); const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "required acknowledged WAL prefix is empty");
    fault.expected_owner = &ShutdownTestPeer::Context(*db); fault.require_job = true;
    fault.expected_owner->SetTestFault(&Fault::Hook, &fault);
    {
        Observe observe(fault);
        if (compaction) {
            pause.Release();
            background_fixture::Wait([&] { return fault.expected_owner->error() == ENOMEM; }, "compaction witness failure did not reach owner");
        } else Exact(db->Flush(), ENOMEM);
        Exact(db->Resume(), ENOMEM); Exact(db->Put({}, "refused", "x"), ENOMEM);
        Ok(independent->Put({}, "independent", "alive")); Ok(independent->SyncWAL()); Ok(independent->Flush());
        Exact(db->Close(), ENOMEM); Exact(db->Close(), ENOMEM);
    }
    Require(fault.fired >= 1 && fault.taken == fault.fired && !fault.wrong_owner,
            "native producer bypassed real witness codec or matching job");
    if (compaction) Require(many_pages ? fault.parallel > 0 && fault.serial == 0 : fault.serial > 0 && fault.parallel == 0,
                            "compaction did not exercise intended serial/partitioned branch");
    Require(ShutdownTestPeer::Joined(*db), "segment failure left accepted owners or reserved memory live");
    // Native L0 admission already created its provisional allocator marker.
    // A failed witness must not finalize a new readable metadata image.
    Require(Markers(path) == markers, "failed witness changed run metadata publication");
    for (const auto& [file, bytes] : sources) Require(Read(file) == bytes, "failed witness changed committed source SST");
    const auto wal_after = Read(wal);
    Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "failed witness changed uncovered acknowledged WAL");
    fault.expected_owner->SetTestFault(nullptr, nullptr); pause.Release(); db.reset();
    Ok(DB::Open(options, path.string(), &db)); CheckModel(*db, model, rows);
    Bytes value; Require(db->Get({}, "refused", &value).IsNotFound(), "refused mutation replayed");
    Ok(db->Close()); Ok(independent->Close()); independent.reset();
    Ok(DB::Open(options, (root / "independent").string(), &independent));
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "alive", "independent DB was poisoned"); Ok(independent->Close());
}
void ParallelDrain(const fs::path& root, bool bound) {
    fs::create_directories(root);
    // Same standalone small-record geometry as test_parallel_flush. Only two
    // worker lanes are needed to hold one real SST while the other publishes a
    // witness. Engine thresholds and the production profile are untouched.
    constexpr size_t records = 100003, shards = 4;
    std::vector<std::unique_ptr<Memtable>> owned; std::vector<Memtable*> tables;
    for (size_t i = 0; i < shards; ++i) {
        owned.push_back(std::make_unique<Memtable>(128u << 20, 192)); tables.push_back(owned.back().get());
    }
    const Bytes value(120, 'v');
    for (size_t i = records; i-- > 0;) {
        const auto key = Key(static_cast<unsigned>(i));
        Require(tables[i % shards]->Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                    value.data(), value.size(), i + 1) == Memtable::PutResult::kInserted, "fixture memtable filled");
    }
    IoRetryContext owner, foreign; IoRetryJob job(owner), foreign_job(foreign);
    Fault fault(bound ? Mode::CodecMemory : Mode::WriteBug, root);
    fault.expected_owner = &owner; fault.expected_job = &job; fault.hold_sibling = true;
    owner.SetTestFault(&Fault::Hook, &fault); auto routes = Map(bound ? &owner : nullptr);
    FlushSortExecutor executor(2); Observe observe(fault);
    auto future = std::async(std::launch::async, [&] {
        IoRetryScope scope(bound ? &owner : &foreign, bound ? &job : &foreign_job);
        std::error_code error;
        try {
            (void)FlushMemtables(tables, "bucket-0", root.string(), 16, 16, 3, routes.get(), error, &executor);
        } catch (const IoShutdownError& failure) { return failure.code().value(); }
        return 0;
    });
    struct Drain {
        Fault& fault; std::future<int>& future;
        ~Drain() { fault.released = true; if (future.valid()) future.wait(); }
    } drain{fault, future};
    Require(future.wait_for(std::chrono::seconds(15)) == std::future_status::ready,
            "terminal witness error did not drain its retained SST sibling");
    Require(future.get() == (bound ? ENOMEM : EILSEQ) && fault.fired == 1 && fault.refused > 0 &&
                fault.other_writes > 0 && !fault.wait_expired && !fault.setup_failed && !fault.wrong_owner,
            "parallel witness fixture did not join the exact failed-step producer");
    Require(!foreign.closing() && !foreign.background_error(), "parallel standalone flush adopted foreign ambient owner");
    if (bound) Require(owner.error() == ENOMEM && owner.retrying_requests() == 0,
                       "bound parallel producer lost initiating errno or retry owner");
    else Require(fault.rejected_fd_closed == 1, "ownerless producer retained rejected witness FD");
    for (const auto& file : fs::directory_iterator(root))
        Require(file.path().extension() != ".rmeta" && file.path().extension() != ".rmanifest" &&
                    file.path().extension() != ".marker",
                "failed parallel witness published a run marker");
    for (size_t i = 0; i < records; ++i) {
        const auto key = Key(static_cast<unsigned>(i)); Bytes found;
        Require(tables[i % shards]->Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), found) && found == value,
                "failed parallel witness consumed source memtable bytes");
    }
    foreign_job.Complete();
}
}

int main() {
    char pattern[] = "/tmp/axiom-trl-segment-failure-XXXXXX";
    const char* made = ::mkdtemp(pattern); if (!made) return 1;
    const fs::path root(made);
    try {
        DirectFailures(root / "direct"); RewriteAndEmpty(root / "rewrite");
        ParallelDrain(root / "parallel-bound", true);
        ParallelDrain(root / "parallel-ownerless", false);
        NativeCase(root / "flush", false, false);
        NativeCase(root / "compaction-serial", true, false);
        NativeCase(root / "compaction-partitioned", true, true);
        fs::remove_all(root);
        std::cout << "PASS detached witness codec/write errors, owner isolation, sibling drain, full rewrite and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
