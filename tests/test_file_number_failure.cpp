#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "database.h"
#include "file_number_allocator.h"
#include "wal_frame.h"
#include "background_error_fixture.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

namespace {
struct CounterFault;
std::mutex fault_mutex;
CounterFault* fault = nullptr;
struct CounterFault {
    const std::string directory, temporary, destination;
    const bool directory_sync;
    const int error;
    bool armed = false, fired = false;
    pid_t rename_thread = 0;
    explicit CounterFault(std::string path, bool directory_barrier)
        : directory(std::move(path)), temporary(directory + "/file-numbers.meta.tmp"),
          destination(directory + "/file-numbers.meta"), directory_sync(directory_barrier),
          error(directory_barrier ? ENOSPC : EIO) {
        std::lock_guard<std::mutex> lock(fault_mutex);
        if (fault) std::abort();
        fault = this;
    }
    ~CounterFault() { std::lock_guard<std::mutex> lock(fault_mutex); fault = nullptr; }
    void Arm() { std::lock_guard<std::mutex> lock(fault_mutex); armed = true; }
    void Release() { std::lock_guard<std::mutex> lock(fault_mutex); armed = false; }
    bool Fired() { std::lock_guard<std::mutex> lock(fault_mutex); return fired; }
    int Fsync(int fd) {
        if (!armed || fired) return 0;
        char link[64], path[4096];
        std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const ssize_t size = ::readlink(link, path, sizeof(path));
        if (size <= 0 || static_cast<size_t>(size) == sizeof(path)) return 0;
        path[size] = '\0';
        // Directory barriers are matched to this exact reservation's rename
        // thread, never a concurrent WAL/flush directory fsync in the same DB.
        const bool match = directory_sync
            ? rename_thread == static_cast<pid_t>(::syscall(SYS_gettid)) && path == directory
            : path == temporary;
        if (!match) return 0;
        fired = true; // one refusal; every later syscall may succeed
        return error;
    }
    void Renamed(const char* from, const char* to) {
        if (armed && directory_sync && !fired && from == temporary && to == destination)
            rename_thread = static_cast<pid_t>(::syscall(SYS_gettid));
    }
};
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
    {
        std::lock_guard<std::mutex> lock(fault_mutex);
        if (const int error = fault ? fault->Fsync(fd) : 0) { errno = error; return -1; }
    }
    return __real_fsync(fd);
}
extern "C" int __real_rename(const char*, const char*);
extern "C" int __wrap_rename(const char* from, const char* to) {
    const int result = __real_rename(from, to);
    if (result == 0) {
        std::lock_guard<std::mutex> lock(fault_mutex);
        if (fault) fault->Renamed(from, to);
    }
    return result;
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
    static uint64_t Next(DB& db, std::error_code& error) { return Native(db).file_numbers_->Allocate(error); }
    static std::string CurrentWal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_);
        return native.current_wal_file_path_;
    }
    static bool CompleteL0(DB& db) { return Native(db).L0GenerationReadyOnDisk(); }
    static int Error(DB& db) { return Native(db).shutdown_io_.error(); }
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
using Path = std::filesystem::path;
using Bytes = std::vector<uint8_t>;
using Model = std::map<std::string, std::string>;
void Require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void ExactError(const Status& status, int error) {
    Require(status.IsIOError() && status.message() == std::error_code(error, std::system_category()).message(),
        "reservation error lost its original errno/status");
}
Bytes Read(const Path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read evidence file " + path.string());
    return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>{});
}
std::map<Path, Bytes> Files(const Path& root, const char* extension) {
    std::map<Path, Bytes> result;
    for (const auto& file : std::filesystem::directory_iterator(root))
        if (file.is_regular_file() && file.path().extension() == extension)
            result.emplace(file.path().filename(), Read(file.path()));
    return result;
}
void WalPrefixes(const Path& root, const std::map<Path, Bytes>& before) {
    for (const auto& entry : before) {
        const auto after = Read(root / entry.first);
        Require(after.size() >= entry.second.size() &&
            std::equal(entry.second.begin(), entry.second.end(), after.begin()),
            "terminal reservation failure removed or changed accepted WAL prefix");
    }
}
std::string Key(unsigned i) { char key[24]; std::snprintf(key, sizeof(key), "key-%06u", i); return key; }
void AddRound(DB& db, unsigned round, Model& model) {
    for (unsigned i = round * 16; i != (round + 1) * 16; ++i) {
        const auto key = Key(i), value = i % 7 == 0 ? std::string() : "value-" + std::to_string(i);
        Ok(db.Put({}, key, value)); model[key] = value;
        if (i % 5 == 0) { Ok(db.Delete({}, key)); model.erase(key); }
    }
    if (round) { Ok(db.Put({}, Key(1), "overwritten")); model[Key(1)] = "overwritten"; }
    Ok(db.SyncWAL());
}
void CheckModel(DB& db, const Model& model) {
    for (unsigned i = 0; i != 32; ++i) {
        Bytes value; const auto status = db.Get({}, Key(i), &value);
        const auto expected = model.find(Key(i));
        if (expected == model.end()) Require(status.IsNotFound(), "deleted/absent key reappeared");
        else { Ok(status); Require(std::string(value.begin(), value.end()) == expected->second, "reopened value changed"); }
    }
    Model actual;
    auto iterator = db.NewIterator();
    Require(static_cast<bool>(iterator), "reopened iterator allocation failed");
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(std::string(iterator->key().view()), std::string(iterator->value().view()));
    Ok(iterator->status()); Require(actual == model, "reopened iterator/model mismatch");
}
uint64_t ExhaustReservation(DB& db) {
    // Real, unused identities consume no SST/storage capacity. This exercises
    // the exact allocator without changing its 1024-ID reservation geometry.
    for (uint64_t count = 0; count < FileNumberAllocator::kReservationSize; ++count) {
        std::error_code error; const uint64_t number = ShutdownTestPeer::Next(db, error);
        Require(!error && number, "cannot consume unused reservation identity");
        if (number % FileNumberAllocator::kReservationSize == 0) return number;
    }
    throw std::runtime_error("reservation boundary not reached");
}
enum class Producer { Flush, Ingest, Compaction };
void RunCase(const Path& root, Producer producer, bool later, bool directory_sync) {
    std::filesystem::create_directories(root);
    const auto path = root / "db";
    CounterFault counter(path.string(), directory_sync); // outlives DB and its joined owners
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    struct Pause {
        DB& db; bool active = true;
        explicit Pause(DB& database) : db(database) { ShutdownTestPeer::Pause(db, true); }
        void Release() { if (active) { active = false; ShutdownTestPeer::Pause(db, false); } }
        ~Pause() { Release(); }
    } pause(*db);
    Model model; AddRound(*db, 0, model);
    if (later) { Ok(db->Flush()); AddRound(*db, 1, model); }
    if (producer == Producer::Compaction) {
        Ok(db->Flush());
        Require(ShutdownTestPeer::CompleteL0(*db), "compaction has no completed two-run cohort");
    }
    // Keep acknowledged data outside every committed source run. Older
    // fully covered WALs may legitimately retire while this fault unwinds;
    // this current file is required recovery authority in every case.
    Ok(db->Put({}, "wal-retained", "acknowledged-unflushed"));
    model["wal-retained"] = "acknowledged-unflushed";
    Ok(db->SyncWAL());
    const uint64_t last_issued = later ? ExhaustReservation(*db) : 0;
    const auto ssts = Files(path, ".sst");
    const Path required_wal(ShutdownTestPeer::CurrentWal(*db));
    const auto wal_bytes = Read(required_wal);
    Require(wal_bytes.size() > wal_frame::kPage, "required WAL has no accepted frame payload");
    const std::map<Path, Bytes> wals{{required_wal.filename(), wal_bytes}};
    const auto bundle = root / "bundle";
    if (producer == Producer::Ingest) {
        bool emitted = false;
        Ok(SstFileWriter::Write({}, bundle.string(), [&](SstFileWriter::Record* record, bool* end) {
            *end = emitted;
            if (!emitted) { record->key = "external-only"; record->value = "never-admitted"; emitted = true; }
            return Status::OK();
        }));
    }
    counter.Arm();
    if (producer == Producer::Flush) ExactError(db->Flush(), counter.error);
    else if (producer == Producer::Ingest) ExactError(db->IngestExternalFile(bundle.string()), counter.error);
    else {
        pause.Release();
        background_fixture::Wait([&] { return ShutdownTestPeer::Error(*db) == counter.error; },
            "automatic compaction did not report failed identity reservation");
    }
    Require(counter.Fired(), "reservation syscall fault never fired");
    counter.Release();
    Require(ShutdownTestPeer::Error(*db) == counter.error, "terminal error not latched");
    std::error_code allocation_error;
    Require(ShutdownTestPeer::Next(*db, allocation_error) == 0 && allocation_error.value() == counter.error,
        "failed reservation issued an identity or forgot its error");
    ExactError(db->Resume(), counter.error); ExactError(db->Put({}, "refused", "x"), counter.error);
    Require(Files(path, ".sst") == ssts, "failed reservation changed physical SST ownership");
    Ok(independent->Put({}, "independent", "survives")); Ok(independent->SyncWAL()); Ok(independent->Flush());
    pause.Release();
    ExactError(db->Close(), counter.error); ExactError(db->Close(), counter.error);
    Require(ShutdownTestPeer::Joined(*db), "failed close left borrowed workers/owners live");
    WalPrefixes(path, wals);
    Require(Files(path, ".sst") == ssts, "failed close retired recoverable SST sources");
    db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    CheckModel(*db, model);
    Bytes value; Require(db->Get({}, "external-only", &value).IsNotFound(), "failed ingest became visible");
    Require(db->Get({}, "refused", &value).IsNotFound(), "refused write replayed");
    const uint64_t renewed = ShutdownTestPeer::Next(*db, allocation_error);
    Require(!allocation_error && renewed > last_issued, "reopen reused a previously issued identity");
    Ok(db->Resume()); Ok(db->Flush()); Ok(db->Close());
    Ok(independent->Close()); independent.reset();
    Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "survives", "independent DB recovery changed");
    Ok(independent->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-file-number-failure-XXXXXX";
    const char* made = ::mkdtemp(pattern); if (!made) return 1;
    const Path root(made);
    try {
        for (const auto producer : {Producer::Flush, Producer::Ingest, Producer::Compaction})
            for (bool later : {false, true}) {
                if (producer == Producer::Compaction && !later) continue;
                for (bool directory : {false, true}) {
                    const std::string name = producer == Producer::Flush ? "flush" : producer == Producer::Ingest ? "ingest" : "compaction";
                    RunCase(root / (name + (later ? "-later" : "-initial") + (directory ? "-directory" : "-file")),
                        producer, later, directory);
                }
            }
        std::filesystem::remove_all(root);
        std::cout << "PASS identity reservation refusal, terminal drain, WAL/source preservation and full reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
