#include "axiom/db.h"
#include "storage_io.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace { thread_local bool fail_sync = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" int __wrap_fsync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}

namespace axiom {
struct WalDurabilityTestPeer {
    static void BeforeSync(DB& db, std::function<void()> hook) {
        db.SetWalDurabilityTestHooks(std::move(hook), {});
    }
};
}

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Isolated correctness geometry, not an engine or benchmark profile.
    axiom::Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
std::string Value(axiom::DB& db, const axiom::ColumnFamilyHandle& family, const std::string& key) {
    std::vector<uint8_t> bytes;
    Ok(db.Get({}, family, key, &bytes));
    return {bytes.begin(), bytes.end()};
}
void Rejected(const fs::path& root) {
    auto options = Fixture();
    options.disable_wal = true;
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, (root / "nowal").string(), &db));
    Require(db->SyncWAL().IsInvalidArgument(), "WAL-disabled barrier reported durability");
    Ok(db->Close());
    Require(db->SyncWAL().code() == axiom::Status::Code::kShutdownInProgress,
            "closed barrier reported durability");
    db.reset();
    Ok(axiom::DB::Open(Fixture(), (root / "empty").string(), &db));
    Ok(db->SyncWAL()); // A new, empty WAL has no unpersisted user writes.
    db->BeginShutdown();
    Require(db->SyncWAL().code() == axiom::Status::Code::kShutdownInProgress,
            "terminal admission did not reject barrier");
    Ok(db->Close());
}
void IndependentProgress(const fs::path& path) {
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path.string(), &db));
    struct Hold {
        std::promise<void> entered, release;
        std::shared_future<void> released = release.get_future().share();
        std::atomic<bool> first{true};
    };
    auto hold = std::make_shared<Hold>();
    // Hook ownership also covers exceptional shutdown, after local scope exit.
    axiom::WalDurabilityTestPeer::BeforeSync(*db, [hold] {
        if (hold->first.exchange(false)) { hold->entered.set_value(); hold->released.wait(); }
    });
    Ok(db->Put({}, "receipt", "visible-before-durable"));
    auto barrier = std::async(std::launch::async, [&] { return db->SyncWAL(); });
    std::future<axiom::Status> writer;
    // Declared after both futures so exceptional cleanup unblocks them first.
    struct Release {
        std::shared_ptr<Hold> state;
        bool done = false;
        ~Release() { if (!done) state->release.set_value(); }
    } cleanup{hold};
    Require(hold->entered.get_future().wait_for(5s) == std::future_status::ready,
            "barrier never reached storage synchronization");
    Require(barrier.wait_for(0s) != std::future_status::ready,
            "barrier returned before storage synchronization");
    std::vector<uint8_t> bytes;
    uint64_t before = 0, after = 0;
    Ok(db->GetWithSeq({}, "receipt", &bytes, &before));
    Require(std::string(bytes.begin(), bytes.end()) == "visible-before-durable",
            "receipt was not independently readable during barrier");
    writer = std::async(std::launch::async, [&] { return db->Put({}, "independent", "progress"); });
    Require(writer.wait_for(5s) == std::future_status::ready,
            "barrier held ordinary write publication ownership");
    Ok(writer.get());
    hold->release.set_value(); cleanup.done = true;
    Ok(barrier.get());
    // The first barrier may cover only the earlier prefix. A second call must
    // cover the write which completed while the first storage sync was held.
    Ok(db->SyncWAL());
    Ok(db->GetWithSeq({}, "receipt", &bytes, &after));
    Require(before == after, "SyncWAL rewrote the receipt or changed its sequence");
    Require(Value(*db, db->DefaultColumnFamily(), "independent") == "progress", "independent value changed");
    Ok(db->Close());
}

void AwaitChild(pid_t child, const char* message) {
    int status = 0;
    Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, message);
}
void Crash(const fs::path& root, bool pool) {
    fs::create_directories(root);
    const auto path = (root / "db").string();
    axiom::storage::Options storage;
    if (pool) {
        storage = {axiom::storage::Backend::PrewrittenFile, (root / "pool").string()};
        axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
    }
    std::cout.flush();
    const auto child = fork();
    Require(child >= 0, "fork crash fixture");
    if (!child) {
        try {
            axiom::storage::Mount mount(path, storage);
            std::unique_ptr<axiom::DB> db;
            Ok(axiom::DB::Open(Fixture(), path, &db));
            std::unique_ptr<axiom::ColumnFamilyHandle> receipts;
            Ok(db->CreateColumnFamily("receipts", {}, &receipts));
            for (unsigned i = 0; i < 96; ++i) {
                const auto key = std::to_string(i);
                axiom::WriteBatch batch;
                Ok(batch.Put(db->DefaultColumnFamily(), key, std::string(4096, char(i % 251))));
                Ok(batch.Put(*receipts, key, "applied-" + key));
                Ok(db->Write({}, batch));
                // Exercise FIFO WAL retirement dependencies, including records
                // appended after an explicit generation rotation and flush.
                if (i == 31 || i == 63) Ok(db->Flush());
            }
            Ok(db->SyncWAL());
            ::_exit(0); // No destructor, flush, or Close can manufacture the pass.
        } catch (const std::exception& error) {
            std::cerr << "crash child: " << error.what() << std::endl; ::_exit(2);
        }
    }
    AwaitChild(child, "SyncWAL did not acknowledge before abrupt exit");
    axiom::storage::Mount mount(path, storage);
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> receipts;
    Ok(db->GetColumnFamily("receipts", &receipts));
    for (unsigned i = 0; i < 96; ++i) {
        const auto key = std::to_string(i);
        Require(Value(*db, db->DefaultColumnFamily(), key) == std::string(4096, char(i % 251)),
                "asynchronous data write lost after successful barrier");
        Require(Value(*db, *receipts, key) == "applied-" + key,
                "atomic cross-family receipt lost after successful barrier");
    }
    Ok(db->SyncWAL());
    Ok(db->Close());
}
void StickyFailure(const fs::path& root) {
    const auto path = root.string();
    std::cout.flush();
    const auto child = fork();
    Require(child >= 0, "fork sticky-failure fixture");
    if (!child) {
        try {
            std::unique_ptr<axiom::DB> db;
            Ok(axiom::DB::Open(Fixture(), path, &db));
            std::unique_ptr<axiom::ColumnFamilyHandle> receipts;
            Ok(db->CreateColumnFamily("receipts", {}, &receipts));
            axiom::WalDurabilityTestPeer::BeforeSync(*db, [] { fail_sync = true; });
            axiom::WriteBatch batch;
            Ok(batch.Put(db->DefaultColumnFamily(), "data", "uncertain"));
            Ok(batch.Put(*receipts, "request", "committed-in-memory"));
            axiom::WriteOptions writes; writes.sync = true;
            Require(db->Write(writes, batch).IsIOError(), "injected sync failure reported success");
            Require(Value(*db, *receipts, "request") == "committed-in-memory", "failed sync did not publish its receipt");
            Require(db->SyncWAL().IsIOError(), "visible receipt hid a sticky WAL durability error");
            Require(db->SyncWAL().IsIOError(), "repeated barrier cleared a sticky WAL durability error");
            ::_exit(0);
        } catch (const std::exception& error) {
            std::cerr << "failure child: " << error.what() << std::endl; ::_exit(2);
        }
    }
    AwaitChild(child, "sticky WAL error was lost before process restart");
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> receipts;
    Ok(db->GetColumnFamily("receipts", &receipts));
    // This fixture failed fsync, not the write, and only killed the process;
    // the OS page cache survives. Recovery must keep data and receipt together.
    Require(Value(*db, db->DefaultColumnFamily(), "data") == "uncertain", "recovery lost written data");
    Require(Value(*db, *receipts, "request") == "committed-in-memory", "recovery split data and receipt");
    Ok(db->SyncWAL()); // Reopen/replay is the permitted way to resolve the old error.
    Ok(db->Close());
}
}

int main() {
    char pattern[] = "/tmp/axiom-sync-wal-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        Rejected(root / "rejected");
        IndependentProgress(root / "progress");
        Crash(root / "directory", false);
        Crash(root / "pool", true);
        StickyFailure(root / "sticky");
        fs::remove_all(root);
        std::cout << "PASS public SyncWAL prefix, independent publication, crash recovery, rotations and sticky errors\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
