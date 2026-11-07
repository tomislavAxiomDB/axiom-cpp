#include "axiom/db.h"
#include "axiom/write_batch.h"
#include "database.h"
#include "background_error_fixture.h"

#include <atomic>
#include <cerrno>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>

namespace axiom {
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static auto HoldActive(DB& db) {
        auto& n = Native(db);
        return Database::ActiveSetLock(n.shutdown_io_, n.active_set_mutex_);
    }
    static auto HoldPreparation(DB& db) {
        auto& n = Native(db);
        return IoAdmissionLock<std::unique_lock<std::mutex>>(n.shutdown_io_, n.memtable_prepare_mutex_);
    }
    static void SealActive(DB& db) {
        auto* set = Native(db).active_memtable_set_.load(std::memory_order_acquire);
        if (!set || !set->GetSequenceRange()) throw std::runtime_error("missing seeded active owner");
        set->Lock();
    }
    static uint64_t WalPositions(DB& db) {
        return Native(db).wal_ring_enq_.position.load(std::memory_order_acquire);
    }
};
}
namespace {
using namespace axiom;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
struct Events {
    std::atomic<bool> active{false}, preparation{false};
    static int Hook(void* p, const char* event) noexcept {
        auto& self = *static_cast<Events*>(p);
        if (!std::strcmp(event, "background-active-admission-wait")) self.active.store(true);
        if (!std::strcmp(event, "background-prepared-lock-wait")) self.preparation.store(true);
        return 0;
    }
};
template<class Lock> struct ReleaseAndDrain {
    Lock& lock;
    std::future<Status>& first;
    std::future<Status>& second;
    ~ReleaseAndDrain() {
        if (lock.owns_lock()) lock.unlock();
        if (first.valid()) first.wait();
        if (second.valid()) second.wait();
    }
};
template<class Lock> ReleaseAndDrain(Lock&, std::future<Status>&, std::future<Status>&) -> ReleaseAndDrain<Lock>;
void RejectsBeforeActiveOwnership(const std::filesystem::path& path) {
    Events events; // hook storage outlives every database owner and request
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    auto& context = ShutdownTestPeer::Context(*db);
    context.SetTestFault(&Events::Hook, &events);
    Ok(db->Put({}, "seed", "value"));
    auto held = ShutdownTestPeer::HoldActive(*db);
    ShutdownTestPeer::SealActive(*db);
    const auto before = ShutdownTestPeer::WalPositions(*db);
    std::future<Status> admitted, rejected;
    ReleaseAndDrain release{held, admitted, rejected};
    admitted = std::async(std::launch::async, [&] { return db->Put({}, "admitted", "durable"); });
    background_fixture::Wait([&] { return ShutdownTestPeer::WalPositions(*db) > before; },
        "scalar never acquired its WAL position");
    WriteBatch batch; Ok(batch.Put("rejected", "no"));
    rejected = std::async(std::launch::async, [&] { return db->Write({}, batch); });
    background_fixture::Wait([&] { return events.active.load(); }, "batch never waited for active ownership");
    {
    IoRetryJob failed(context);
    { IoRetryScope scope(&context, &failed); IoRetryBackoff("admission-fixture", EIO, 0); }
    Require(rejected.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
        "background error did not wake batch behind held active owner");
    Require(rejected.get().IsIOError(), "pre-admission batch lost background error");
    Require(admitted.wait_for(std::chrono::seconds(0)) != std::future_status::ready,
        "admitted scalar unexpectedly completed under held active owner");
    held.unlock();
    Require(admitted.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
        "accepted scalar was stranded by read-only latch");
    Ok(admitted.get());
    std::vector<uint8_t> value;
    Ok(db->Get({}, "admitted", &value));
    Require(std::string(value.begin(), value.end()) == "durable", "accepted scalar changed value");
    Require(db->Get({}, "rejected", &value).IsNotFound(), "refused batch became visible");
    Require(db->Resume().IsBusy(), "unfinished failed owner was cleared");
    failed.Complete(); Ok(db->Resume());
    }
    Ok(db->Flush()); Ok(db->Close()); db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    std::vector<uint8_t> value;
    Ok(db->Get({}, "admitted", &value));
    Require(db->Get({}, "rejected", &value).IsNotFound(), "refused batch replayed from WAL");
    Ok(db->Close());
}
void RejectsBeforePreparedOwnership(const std::filesystem::path& path) {
    Events events;
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    auto& context = ShutdownTestPeer::Context(*db);
    context.SetTestFault(&Events::Hook, &events);
    Ok(db->Put({}, "seed", "value"));
    auto held = ShutdownTestPeer::HoldPreparation(*db);
    std::future<Status> batch, unused;
    ReleaseAndDrain release{held, batch, unused};
    WriteBatch writes; Ok(writes.DeleteRange("a", "z"));
    batch = std::async(std::launch::async, [&] { return db->Write({}, writes); });
    background_fixture::Wait([&] { return events.preparation.load(); }, "batch never waited for preparation mutex");
    IoRetryJob failed(context);
    { IoRetryScope scope(&context, &failed); IoRetryBackoff("prepare-fixture", EIO, 0); }
    Require(batch.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
        "background error did not wake batch behind held prepare mutex");
    Require(batch.get().IsIOError(), "prepared batch lost background error");
    held.unlock(); failed.Complete(); Ok(db->Resume());
    std::vector<uint8_t> value; Ok(db->Get({}, "seed", &value));
    Ok(db->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-background-admission-XXXXXX";
    const char* made = ::mkdtemp(pattern);
    if (!made) return 1;
    const std::filesystem::path root(made);
    try {
        RejectsBeforeActiveOwnership(root / "active");
        RejectsBeforePreparedOwnership(root / "preparation");
        std::filesystem::remove_all(root);
        std::cout << "PASS pre-admission cancellation, retained accepted WAL write and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
