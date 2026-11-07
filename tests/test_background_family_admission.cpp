#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "database.h"
#include "background_error_fixture.h"

#include <array>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <optional>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace axiom;
void Require(bool okay, const char* message) { if (!okay) throw std::runtime_error(message); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void Refused(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(EIO, std::system_category()).message(),
            "family admission lost retained EIO");
}
struct Fault {
    const std::string prefix;
    std::mutex mutex;
    std::condition_variable changed;
    bool held = false, fail = false, released = false;
    std::atomic<unsigned> waiters{0}, refusals{0};
    explicit Fault(const fs::path& path) : prefix(path.string() + "/") {}
    ~Fault() { Release(); }
    bool Refuse(int fd) {
        char link[64], path[4096];
        std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const auto size = ::readlink(link, path, sizeof(path));
        if (size < 4 || static_cast<size_t>(size) < prefix.size() ||
            std::memcmp(path, prefix.data(), prefix.size()) ||
            std::memcmp(path + size - 4, ".sst", 4)) return false;
        // Only the real root-level flush output is held. The independent
        // ingest preparation must be able to validate/copy its private image.
        if (std::memchr(path + prefix.size(), '/', static_cast<size_t>(size) - prefix.size())) return false;
        std::unique_lock<std::mutex> lock(mutex);
        if (released) return false;
        held = true; changed.notify_all();
        // Retain the real producer buffer before reporting a refusal. This
        // allows administrative callers to arrive before the background latch.
        changed.wait(lock, [&] { return fail || released; });
        if (released) return false;
        refusals.fetch_add(1); return true;
    }
    void Fail() {
        { std::lock_guard<std::mutex> lock(mutex); fail = true; }
        changed.notify_all();
    }
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        changed.notify_all();
    }
    bool Held() { std::lock_guard<std::mutex> lock(mutex); return held; }
    static int Event(void* opaque, const char* site) noexcept {
        auto& fault = *static_cast<Fault*>(opaque);
        if (!std::strcmp(site, "family-admin-wait")) fault.waiters.fetch_add(1);
        return 0;
    }
};
std::atomic<Fault*> current_fault{nullptr};
struct Observe {
    explicit Observe(Fault& fault) { Require(!current_fault.exchange(&fault), "overlapping held flush fixture"); }
    ~Observe() { current_fault.store(nullptr); }
};
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __wrap_write(int fd, const void* bytes, size_t size) {
    if (auto* fault = current_fault.load(); fault && fault->Refuse(fd)) { errno = EIO; return -1; }
    return __real_write(fd, bytes, size);
}
extern "C" ssize_t __wrap_pwrite(int fd, const void* bytes, size_t size, off_t offset) {
    if (auto* fault = current_fault.load(); fault && fault->Refuse(fd)) { errno = EIO; return -1; }
    return __real_pwrite(fd, bytes, size, offset);
}
namespace axiom {
struct ShutdownTestPeer {
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static void Hook(DB& db, IoRetryContext::TestFault hook, void* argument) {
        db.SetShutdownIoTestHook(hook, argument);
    }
    static auto HoldActive(DB& db) {
        auto& native = *db.NativeForTesting();
        return Database::ActiveSetLock(native.shutdown_io_, native.active_set_mutex_);
    }
    static void SealActive(DB& db) {
        auto* active = db.NativeForTesting()->active_memtable_set_.load(std::memory_order_acquire);
        if (!active || !active->GetSequenceRange()) throw std::runtime_error("missing active writer seed");
        active->Lock();
    }
    static uint64_t WalPosition(DB& db) {
        return db.NativeForTesting()->wal_ring_enq_.position.load(std::memory_order_acquire);
    }
    static bool Joined(DB& db) {
        const auto& native = *db.NativeForTesting();
        if (!native.shutdown_complete_.load() || native.in_flight_flushes_.load() ||
            native.in_flight_compactions_.load() || native.active_compaction_work_.load()) return false;
        for (const auto& thread : native.flush_threads_) if (thread.joinable()) return false;
        for (const auto& thread : native.compaction_threads_) if (thread.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
};
}
namespace {
using ActiveLock = decltype(ShutdownTestPeer::HoldActive(std::declval<DB&>()));
void Read(DB& db) {
    std::vector<uint8_t> value; Ok(db.Get({}, "seed", &value));
    Require(std::string(value.begin(), value.end()) == "retained", "held flush lost its readable source");
    auto snapshot = db.GetSnapshot(); Ok(db.Get(ReadOptions{snapshot}, "seed", &value));
    auto iterator = db.NewIterator(); iterator->SeekToFirst();
    Require(iterator->Valid(), "failed administrative wait blocked iterator access");
    Ok(iterator->status());
}
void Admission(const fs::path& root, bool arrive_before_failure) {
    fs::create_directories(root);
    const auto path = root / "db";
    Fault fault(path); // callback storage outlives joined native owners
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    std::unique_ptr<ColumnFamilyHandle> existing, refused;
    Ok(db->CreateColumnFamily("existing", {}, &existing));
    // Keep first transaction activation separate from this administrative
    // admission slice; ordinary read transactions already have a shared lease.
    std::unique_ptr<Transaction> transaction;
    Ok(db->BeginTransaction({}, {}, &transaction)); Ok(transaction->Rollback()); transaction.reset();
    Ok(db->Put({}, "seed", "retained")); Ok(db->SyncWAL());
    const auto bundle = root / "bundle";
    bool emitted = false;
    Ok(SstFileWriter::Write({}, bundle.string(), [&](auto* record, bool* end) {
        if (emitted) { *end = true; return Status{}; }
        record->key = "imported-key"; record->value = "never-admitted";
        emitted = true; return Status{};
    }));
    ShutdownTestPeer::Hook(*db, &Fault::Event, &fault);
    Observe observe(fault);
    std::array<std::future<Status>, 4> administrators;
    std::optional<ActiveLock> held_writer;
    std::future<Status> admitted;
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    struct Drain {
        std::unique_ptr<DB>& db;
        Fault& fault;
        std::optional<ActiveLock>& held_writer;
        std::future<Status>& admitted;
        std::future<Status>& flushing;
        std::array<std::future<Status>, 4>& administrators;
        ~Drain() {
            if (held_writer && held_writer->owns_lock()) held_writer->unlock();
            fault.Release();
            bool pending = flushing.valid() || admitted.valid();
            for (const auto& future : administrators) pending = pending || future.valid();
            if (pending && db) db->BeginShutdown();
            if (flushing.valid()) flushing.wait();
            if (admitted.valid()) admitted.wait();
            for (auto& future : administrators) if (future.valid()) future.wait();
        }
    } drain{db, fault, held_writer, admitted, flushing, administrators};
    background_fixture::Wait([&] { return fault.Held(); }, "actual SST writer did not hold its buffer");
    // Completion barriers no longer retain a family lease. Hold an actual
    // admitted writer instead: its WAL cell is published before it waits for
    // the sealed active-set owner, and must finish even if a later job fails.
    Ok(db->Put({}, "writer-seed", "accepted"));
    held_writer.emplace(ShutdownTestPeer::HoldActive(*db));
    ShutdownTestPeer::SealActive(*db);
    const auto before_writer = ShutdownTestPeer::WalPosition(*db);
    admitted = std::async(std::launch::async, [&] { return db->Put({}, "admitted-writer", "accepted"); });
    background_fixture::Wait([&] { return ShutdownTestPeer::WalPosition(*db) > before_writer; },
                            "family fixture writer never published its accepted WAL cell");
    if (!arrive_before_failure) {
        fault.Fail();
        background_fixture::Wait([&] { return ShutdownTestPeer::Context(*db).background_error() == EIO; },
                                "held flush did not publish EIO before administrative admission");
    } else Require(!ShutdownTestPeer::Context(*db).background_error(), "fixture failed before waiter arrival");
    administrators[0] = std::async(std::launch::async, [&] {
        return db->CreateColumnFamily("refused", {}, &refused);
    });
    administrators[1] = std::async(std::launch::async, [&] { return db->DropColumnFamily(*existing); });
    administrators[2] = std::async(std::launch::async, [&] {
        return db->CreateCheckpoint((root / "refused-checkpoint").string());
    });
    administrators[3] = std::async(std::launch::async, [&] { return db->IngestExternalFile(bundle.string()); });
    if (arrive_before_failure) {
        background_fixture::Wait([&] { return fault.waiters.load() == administrators.size(); },
                                "administrators did not all enter the armed family wait");
        bool prepared = false;
        for (const auto& file : fs::directory_iterator(path))
            prepared = prepared || file.path().filename().string().rfind(".ingest-", 0) == 0;
        Require(prepared, "ingest did not retain its completed private preparation before admission");
        for (auto& future : administrators)
            Require(future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
                    "administrator bypassed the admitted writer's family lease");
        fault.Fail();
    }
    for (auto& future : administrators) {
        Require(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
                "latched error did not cancel exclusive family admission");
        Refused(future.get());
    }
    Require(fault.waiters.load() == (arrive_before_failure ? administrators.size() : 0u),
            "already-latched administrator entered an unnecessary lock wait");
    Require(flushing.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready && fault.refusals,
            "administrative refusal incorrectly released the retained flush");
    Require(admitted.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
            "administrative refusal bypassed the retained admitted writer");
    held_writer->unlock();
    Require(admitted.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
            "latched error prevented an already admitted writer from finishing");
    Ok(admitted.get());
    Require(!refused && !fs::exists(root / "refused-checkpoint"), "refused administration published output");
    std::unique_ptr<ColumnFamilyHandle> retained;
    Ok(db->GetColumnFamily("existing", &retained));
    Require(db->GetColumnFamily("refused", &refused).IsNotFound(), "refused family was registered");
    std::vector<uint8_t> absent;
    Require(db->Get({}, "imported-key", &absent).IsNotFound(), "refused prepared ingest published a key");
    for (const auto& file : fs::directory_iterator(path))
        Require(file.path().filename().string().rfind(".ingest-", 0) != 0,
                "refused prepared ingest retained its private staging directory");
    Read(*db);
    Ok(db->BeginTransaction({}, {}, &transaction));
    std::vector<uint8_t> value; Ok(transaction->Get("seed", &value)); Ok(transaction->Rollback()); transaction.reset();
    Ok(independent->Put({}, "independent", "healthy")); Ok(independent->SyncWAL());
    Require(db->Resume().code() == Status::Code::kBusy, "Resume cleared retained failed flush");
    fault.Release();
    Require(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready,
            "flush did not complete after releasing its exact retained write");
    Refused(flushing.get());
    Ok(db->Resume());
    Ok(db->CreateColumnFamily("after-resume", {}, &refused));
    Ok(db->Put({}, "resumed", "healthy")); Ok(db->SyncWAL());
    Ok(db->Close()); Require(ShutdownTestPeer::Joined(*db), "healthy Close left native workers live");
    ShutdownTestPeer::Hook(*db, nullptr, nullptr);
    retained.reset(); existing.reset(); refused.reset(); db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Read(*db);
    for (const char* key : {"writer-seed", "admitted-writer"}) {
        Ok(db->Get({}, key, &absent));
        Require(std::string(absent.begin(), absent.end()) == "accepted", "admitted family writer was lost on reopen");
    }
    Require(db->Get({}, "imported-key", &absent).IsNotFound(), "refused ingest replayed after reopen");
    Ok(db->Close());
    Ok(independent->Close());
}
void CloseLifetime(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db";
    Fault fault(path);
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(db->Put({}, "seed", "retained")); Ok(db->SyncWAL());
    Observe observe(fault);
    std::future<Status> closing;
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    struct Drain {
        std::unique_ptr<DB>& db; Fault& fault; std::future<Status>& flushing; std::future<Status>& closing;
        ~Drain() {
            fault.Release();
            if (db && (flushing.valid() || closing.valid())) db->BeginShutdown();
            if (flushing.valid()) flushing.wait();
            if (closing.valid()) closing.wait();
        }
    } drain{db, fault, flushing, closing};
    background_fixture::Wait([&] { return fault.Held(); }, "Close fixture has no held write");
    closing = std::async(std::launch::async, [&] { return db->Close(); });
    background_fixture::Wait([&] { return ShutdownTestPeer::Context(*db).closing(); },
                            "Close did not announce its terminal intent");
    Require(closing.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready &&
            flushing.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
            "Close retired native state while Flush still owned its producer buffer");
    fault.Fail();
    Require(flushing.wait_for(std::chrono::seconds(10)) == std::future_status::ready &&
            closing.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
            "Close did not drain after held syscall reported its refusal");
    Refused(flushing.get()); Refused(closing.get());
    Require(ShutdownTestPeer::Joined(*db), "failed Close left native borrowers alive");
    fault.Release(); db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Read(*db); Ok(db->Close());
}
void HealthyRelease(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db";
    Fault fault(path);
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(db->Put({}, "seed", "retained"));
    ShutdownTestPeer::Hook(*db, &Fault::Event, &fault);
    Observe observe(fault);
    std::unique_ptr<ColumnFamilyHandle> family;
    std::future<Status> creating, admitted;
    std::optional<ActiveLock> held_writer;
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    struct Drain {
        DB& db; Fault& fault; std::optional<ActiveLock>& held_writer;
        std::future<Status>& admitted; std::future<Status>& flushing; std::future<Status>& creating;
        ~Drain() {
            if (held_writer && held_writer->owns_lock()) held_writer->unlock();
            fault.Release();
            if (flushing.valid() || creating.valid() || admitted.valid()) db.BeginShutdown();
            if (admitted.valid()) admitted.wait();
            if (flushing.valid()) flushing.wait();
            if (creating.valid()) creating.wait();
        }
    } drain{*db, fault, held_writer, admitted, flushing, creating};
    background_fixture::Wait([&] { return fault.Held(); }, "healthy release has no held write");
    Ok(db->Put({}, "writer-seed", "accepted"));
    held_writer.emplace(ShutdownTestPeer::HoldActive(*db));
    ShutdownTestPeer::SealActive(*db);
    const auto before_writer = ShutdownTestPeer::WalPosition(*db);
    admitted = std::async(std::launch::async, [&] { return db->Put({}, "admitted-writer", "accepted"); });
    background_fixture::Wait([&] { return ShutdownTestPeer::WalPosition(*db) > before_writer; },
                            "healthy family writer never published its accepted WAL cell");
    creating = std::async(std::launch::async, [&] { return db->CreateColumnFamily("after-flush", {}, &family); });
    background_fixture::Wait([&] { return fault.waiters == 1; }, "healthy administrator did not arm its wait");
    Require(creating.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
            "healthy administrator bypassed the admitted writer lease");
    // No failure publication or timeout can wake this waiter. The ordinary
    // shared family unlock after the admitted writer must publish the event;
    // the independent completion barrier remains held by its cold lease.
    held_writer->unlock();
    Require(admitted.wait_for(std::chrono::seconds(10)) == std::future_status::ready &&
            creating.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "ordinary family lease release did not wake administrative admission");
    Ok(admitted.get()); Ok(creating.get());
    Require(flushing.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
            "healthy family admission unexpectedly completed the held flush");
    fault.Release();
    Require(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready,
            "healthy flush failed to finish after its retained write was released");
    Ok(flushing.get());
    Require(family && !fault.refusals && !ShutdownTestPeer::Context(*db).background_error(),
            "healthy family wake manufactured an error");
    Read(*db); Ok(db->Close());
    ShutdownTestPeer::Hook(*db, nullptr, nullptr);
}
}
int main() {
    char pattern[] = "/tmp/axiom-family-admission-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        Admission(fs::path(directory) / "waiting", true);
        Admission(fs::path(directory) / "latched", false);
        HealthyRelease(fs::path(directory) / "healthy-release");
        CloseLifetime(fs::path(directory) / "close");
        fs::remove_all(directory);
        std::cout << "PASS cancellable family administration, admitted writer leases and cold Flush drainage\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " fixture=" << directory << '\n'; return 1;
    }
}
