#include "axiom/db.h"
#include "axiom/write_batch.h"
#include "database.h"
#include "background_error_fixture.h"

#include <condition_variable>
#include <filesystem>
#include <iostream>

namespace axiom {
struct ShutdownTestPeer {
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static void Hook(DB& db, IoRetryContext::TestFault hook, void* state) {
        db.SetShutdownIoTestHook(hook, state);
    }
    static void Activation(DB& db, std::function<void(bool)> hook) {
        db.SetTransactionActivationTestHook(std::move(hook));
    }
    static void BeforeSync(DB& db, std::function<void()> hook) {
        db.SetWalDurabilityTestHooks(std::move(hook), {});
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
    static bool ShutdownComplete(DB& db) { return db.NativeForTesting()->shutdown_complete_.load(); }
};
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __wrap_write(int fd, const void* bytes, size_t size) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_write(fd, bytes, size);
}
extern "C" ssize_t __wrap_pwrite(int fd, const void* bytes, size_t size, off_t offset) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_pwrite(fd, bytes, size, offset);
}
namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace std::chrono_literals;
void Require(bool okay, const char* why) { if (!okay) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
struct Events {
    std::atomic<unsigned> cold{0}, closing{0}, arrivals{0}, activations{0};
    static int Hook(void* opaque, const char* event) noexcept {
        auto& state = *static_cast<Events*>(opaque);
        if (!std::strcmp(event, "cold-operation-unlocked")) ++state.cold;
        if (!std::strcmp(event, "close-waiting-cold")) ++state.closing;
        return 0;
    }
    void Install(DB& db) {
        ShutdownTestPeer::Hook(db, &Hook, this);
        ShutdownTestPeer::Activation(db, [this](bool exclusive) {
            if (exclusive) ++activations;
            else ++arrivals;
        });
    }
    void Clear(DB& db) {
        ShutdownTestPeer::Activation(db, {});
        ShutdownTestPeer::Hook(db, nullptr, nullptr);
    }
};
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool held = false, released = false;
    void Hold() {
        std::unique_lock<std::mutex> lock(mutex);
        held = true; changed.notify_all();
        changed.wait(lock, [&] { return released; });
    }
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        changed.notify_all();
    }
    bool Held() { std::lock_guard<std::mutex> lock(mutex); return held; }
};
void Read(DB& db, Transaction& transaction, const char* expected = "retained") {
    std::vector<uint8_t> value;
    Ok(db.Get({}, "seed", &value));
    Require(std::string(value.begin(), value.end()) == expected, "barrier changed committed point read");
    auto snapshot = db.GetSnapshot(); Ok(db.Get(ReadOptions{snapshot}, "seed", &value));
    Ok(transaction.Get("seed", &value));
    Require(std::string(value.begin(), value.end()) == expected, "first transaction missed prior mutation");
    auto iterator = transaction.NewIterator(); iterator->Seek("seed");
    Require(iterator->Valid() && iterator->key().ToString() == "seed" &&
            iterator->value().ToString() == expected, "first transaction iterator lost retained value");
    Ok(iterator->status());
    auto committed = db.NewIterator(); committed->Seek("seed");
    Require(committed->Valid(), "barrier blocked committed iterator"); Ok(committed->status());
}
void FirstDuringFailedFlush(const fs::path& path) {
    Events events; // callbacks outlive the database and all exceptional joins
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (path.string() + "-independent"), &independent));
    Ok(db->Put({}, "seed", "retained")); Ok(db->SyncWAL());
    events.Install(*db);
    background_fixture::SstWriteFault fault(path.string());
    std::unique_ptr<Transaction> transaction;
    std::future<Status> beginning;
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    struct Drain {
        DB& db; background_fixture::SstWriteFault& fault;
        std::future<Status>& flushing; std::future<Status>& beginning;
        ~Drain() {
            fault.Release();
            if (flushing.valid() || beginning.valid()) db.BeginShutdown();
            if (flushing.valid()) flushing.wait();
            if (beginning.valid()) beginning.wait();
        }
    } drain{*db, fault, flushing, beginning};
    background_fixture::Wait([&] {
        return events.cold == 1 && ShutdownTestPeer::Context(*db).background_error() == EIO;
    }, "actual retained Flush did not publish its recoverable error");
    Require(events.arrivals == 0 && events.activations == 0, "fixture activated transactions too early");
    beginning = std::async(std::launch::async, [&] { return db->BeginTransaction({}, {}, &transaction); });
    Require(beginning.wait_for(5s) == std::future_status::ready,
            "first transaction remained blocked behind failed completion barrier");
    Ok(beginning.get());
    Require(events.activations == 1 && events.arrivals == 1, "first activation checkpoint missing");
    Require(flushing.wait_for(0s) != std::future_status::ready && fault.refused,
            "first transaction incorrectly completed retained Flush");
    Read(*db, *transaction); Ok(transaction->Rollback()); transaction.reset();
    Require(db->Put({}, "refused", "never").IsIOError() && db->Resume().IsBusy(),
            "read transaction cleared failed background ownership");
    Ok(independent->Put({}, "healthy", "independent")); Ok(independent->SyncWAL());
    fault.Release();
    Require(flushing.wait_for(15s) == std::future_status::ready, "retained Flush did not finish");
    Require(flushing.get().IsIOError(), "Flush hid its latched failure after retry succeeded");
    Ok(db->Resume()); Ok(db->Close()); events.Clear(*db); Ok(independent->Close());
    db.reset(); Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    std::vector<uint8_t> value; Ok(db->Get({}, "seed", &value));
    Require(std::string(value.begin(), value.end()) == "retained" &&
            db->Get({}, "refused", &value).IsNotFound(), "failed Flush reopen model changed");
    Ok(db->Close());
}
void FirstDuringWalBarrier(const fs::path& path, bool explicit_empty_write, bool close_while_held) {
    Events events;
    auto gate = std::make_shared<Gate>();
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    events.Install(*db);
    ShutdownTestPeer::BeforeSync(*db, [gate] { gate->Hold(); });
    Ok(db->Put({}, "seed", "retained"));
    std::unique_ptr<Transaction> transaction;
    std::future<Status> beginning, closing;
    auto barrier = std::async(std::launch::async, [&] {
        WriteOptions options; options.sync = true;
        return explicit_empty_write ? db->Write(options, WriteBatch{}) : db->SyncWAL();
    });
    struct Drain {
        DB& db; Gate& gate;
        std::future<Status>& barrier; std::future<Status>& beginning; std::future<Status>& closing;
        ~Drain() {
            gate.Release();
            if (barrier.valid() || beginning.valid() || closing.valid()) db.BeginShutdown();
            if (barrier.valid()) barrier.wait();
            if (beginning.valid()) beginning.wait();
            if (closing.valid()) closing.wait();
        }
    } drain{*db, *gate, barrier, beginning, closing};
    background_fixture::Wait([&] { return gate->Held() && events.cold == 1; },
                            "WAL barrier did not retain actual synchronization ownership");
    Require(events.activations == 0 && events.arrivals == 0, "WAL fixture activated transactions early");
    beginning = std::async(std::launch::async, [&] { return db->BeginTransaction({}, {}, &transaction); });
    Require(beginning.wait_for(5s) == std::future_status::ready,
            "first transaction remained blocked behind empty WAL barrier");
    Ok(beginning.get()); Require(events.activations == 1, "WAL first activation checkpoint missing");
    Read(*db, *transaction); Ok(transaction->Rollback()); transaction.reset();
    Require(barrier.wait_for(0s) != std::future_status::ready,
            "read transaction returned a false durability completion");
    if (close_while_held) {
        closing = std::async(std::launch::async, [&] { return db->Close(); });
        background_fixture::Wait([&] { return events.closing == 1; }, "Close did not reach cold owner drain");
        Require(closing.wait_for(0s) != std::future_status::ready && barrier.wait_for(0s) != std::future_status::ready &&
                !ShutdownTestPeer::ShutdownComplete(*db), "Close retired native WAL state with a borrowed barrier");
    }
    gate->Release();
    Require(barrier.wait_for(10s) == std::future_status::ready, "WAL barrier did not finish after real sync release");
    const auto status = barrier.get();
    if (close_while_held) {
        Require(status.code() == Status::Code::kShutdownInProgress, "drained barrier lost concurrent Close status");
        Require(closing.wait_for(15s) == std::future_status::ready, "Close failed to join drained cold owner");
        Ok(closing.get()); Require(ShutdownTestPeer::Joined(*db), "Close left WAL/native borrowers alive");
    } else Ok(status);
    // The WAL worker owns this callback until joined. Keep the released gate
    // installed through Close instead of racing callback replacement.
    Ok(db->Close()); ShutdownTestPeer::BeforeSync(*db, {}); events.Clear(*db);
    db.reset(); Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    std::vector<uint8_t> value; Ok(db->Get({}, "seed", &value));
    Require(std::string(value.begin(), value.end()) == "retained", "WAL barrier lost prior write on reopen");
    Ok(db->Close());
}
void FirstDrainsAcceptedWriter(const fs::path& path) {
    Events events;
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(db->Put({}, "seed", "before")); events.Install(*db);
    auto held = ShutdownTestPeer::HoldActive(*db); ShutdownTestPeer::SealActive(*db);
    const auto before = ShutdownTestPeer::WalPosition(*db);
    std::unique_ptr<Transaction> transaction;
    std::future<Status> beginning;
    auto writer = std::async(std::launch::async, [&] { return db->Put({}, "seed", "admitted-before-activation"); });
    struct Drain {
        decltype(held)& lock; std::future<Status>& writer; std::future<Status>& beginning;
        ~Drain() {
            if (lock.owns_lock()) lock.unlock();
            if (writer.valid()) writer.wait();
            if (beginning.valid()) beginning.wait();
        }
    } drain{held, writer, beginning};
    background_fixture::Wait([&] { return ShutdownTestPeer::WalPosition(*db) > before; },
                            "preactivation scalar never published an accepted WAL cell");
    beginning = std::async(std::launch::async, [&] {
        TransactionOptions options; options.serializable = true;
        return db->BeginTransaction({}, options, &transaction);
    });
    background_fixture::Wait([&] { return events.arrivals == 1; }, "first activation did not arrive");
    Require(events.activations == 0 && beginning.wait_for(0s) != std::future_status::ready &&
            writer.wait_for(0s) != std::future_status::ready, "first activation bypassed an admitted writer");
    held.unlock();
    Require(writer.wait_for(10s) == std::future_status::ready && beginning.wait_for(5s) == std::future_status::ready,
            "first activation failed to drain the accepted writer");
    Ok(writer.get()); Ok(beginning.get()); Require(events.activations == 1, "first writer drain did not activate tracking");
    // Do not create an iterator here: its conservative epoch would mask the
    // point-read conflict check exercised by this first transaction.
    std::vector<uint8_t> value;
    Ok(transaction->Get("seed", &value));
    Require(std::string(value.begin(), value.end()) == "admitted-before-activation",
            "first snapshot was captured before its admitted writer completed");
    Ok(transaction->Put("private", "never-published"));
    Ok(db->Put({}, "seed", "changed-after-activation"));
    Require(transaction->Commit().IsBusy(), "first transaction lost a post-activation conflict");
    Ok(transaction->Rollback()); transaction.reset();
    TransactionOptions serial; serial.serializable = true;
    Ok(db->BeginTransaction({}, serial, &transaction));
    auto scan = transaction->NewIterator(); scan->SeekToFirst(); Ok(scan->status());
    Ok(db->Put({}, "phantom", "tracked"));
    Require(transaction->Commit().IsBusy(), "activation lost the conservative iterator mutation epoch");
    Ok(transaction->Rollback()); scan.reset(); transaction.reset();
    Ok(db->SyncWAL()); Ok(db->Close()); events.Clear(*db); db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(db->Get({}, "seed", &value));
    Require(std::string(value.begin(), value.end()) == "changed-after-activation", "accepted writer conflict model lost");
    Ok(db->Get({}, "phantom", &value));
    Require(std::string(value.begin(), value.end()) == "tracked" && db->Get({}, "private", &value).IsNotFound(),
            "rejected transaction changed the recovered model");
    Ok(db->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-first-barrier-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        FirstDuringFailedFlush(fs::path(directory) / "flush");
        FirstDuringWalBarrier(fs::path(directory) / "sync-wal", false, false);
        FirstDuringWalBarrier(fs::path(directory) / "empty-write-close", true, true);
        FirstDrainsAcceptedWriter(fs::path(directory) / "admitted-writer");
        fs::remove_all(directory);
        std::cout << "PASS first transaction activation, cold barriers, accepted writer tracking and Close drainage\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " fixture=" << directory << '\n'; return 1;
    }
}
