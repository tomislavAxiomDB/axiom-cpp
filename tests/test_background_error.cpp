#include "axiom/db.h"
#include "axiom/c.h"
#include "axiom/statistics.h"
#include "database.h"
#include "background_error_fixture.h"
#include <cerrno>
#include <filesystem>
#include <iostream>

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_pwrite(fd, data, size, offset);
}
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_write(fd, data, size);
}
namespace axiom {
struct ShutdownTestPeer {
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static void PauseAutomatic(DB& db, bool pause) {
        auto& native = *db.NativeForTesting();
        {
            std::lock_guard<std::mutex> lock(native.compacting_mutex_);
            native.manual_compaction_active_.store(pause, std::memory_order_release);
        }
        native.compaction_cv_.notify_all();
    }
    static void Quiesce(DB& db) {
        auto& native = *db.NativeForTesting();
        std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
        native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
    }
    static bool CompleteL0Generation(DB& db) { return db.NativeForTesting()->L0GenerationReadyOnDisk(); }
};
}
namespace {
using namespace axiom;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const Status& s) { if (!s.ok()) throw std::runtime_error(s.ToString()); }
void Ok(axiom_status_t s) { if (s.code) throw std::runtime_error(s.message); }
void Refused(const Status& s) { Require(s.code() == Status::Code::kIOError, "mutation/barrier lost background error"); }
void Refused(axiom_status_t s) { Require(s.code == AXIOM_IO_ERROR, "C mutation/barrier lost background error"); }
uint64_t Property(DB& db, const char* name) {
    uint64_t value = UINT64_MAX; Require(db.GetIntProperty(name, &value), "missing error property"); return value;
}
axiom_slice_t Text(const char* text) { return {text, std::strlen(text)}; }
uint64_t Property(axiom_db_t* db, const char* name) {
    uint64_t value = UINT64_MAX; Ok(axiom_get_int_property(db, Text(name), &value)); return value;
}
void Read(DB& db, const ReadOptions& options = {}) {
    std::vector<uint8_t> value; Ok(db.Get(options, "seed", &value));
    Require(std::string(value.begin(), value.end()) == "value", "acknowledged bytes changed");
}
void Public(const std::filesystem::path& root) {
    const auto path = (root / "public").string();
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path, &db));
    Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    Ok(db->Put({}, "seed", "value"));
    std::unique_ptr<ColumnFamilyHandle> family;
    Ok(db->CreateColumnFamily("existing", {}, &family));
    auto snapshot = db->GetSnapshot();
    std::unique_ptr<Transaction> pending;
    Ok(db->BeginTransaction({}, {}, &pending)); Ok(pending->Put("pending", "commit-after-resume"));
    Ok(pending->SetSavePoint());
    TransactionOptions pessimistic; pessimistic.mode = TransactionOptions::Mode::kPessimistic;
    std::unique_ptr<Transaction> owner;
    Ok(db->BeginTransaction({}, pessimistic, &owner)); Ok(owner->Put("waited", "private"));
    WriteOptions wait_options; wait_options.lock_timeout_ms = 20000;
    auto waiting = std::async(std::launch::async, [&] { return db->Put(wait_options, "waited", "must-not-publish"); });
    struct ReleaseWaiter {
        std::unique_ptr<Transaction>& owner; std::future<Status>& waiting;
        ~ReleaseWaiter() { if (owner) owner->Rollback(); if (waiting.valid()) waiting.wait(); }
    } release_waiter{owner, waiting};
    background_fixture::Wait([&] { return Property(*db, "axiom.transaction-lock-waiters") == 1; }, "writer never reached safe lock wait");
    background_fixture::SstWriteFault fault(path);
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    background_fixture::Drain drain{fault, flushing};
    background_fixture::Wait([&] { return Property(*db, "axiom.background-error") == EIO; }, "flush did not latch write refusal");
    Require(fault.refused.load() && Property(*db, "axiom.failed-background-jobs") > 0 &&
        Property(*db, "axiom.read-only-error") == 1, "failed owner/read-only state missing");
    Require(db->Resume().code() == Status::Code::kBusy, "Resume cleared a live failed owner");
    Ok(owner->Rollback()); owner.reset();
    Require(waiting.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "writer remained asleep after owner release");
    Refused(waiting.get()); // It entered before the error and must recheck after waiting.
    Refused(db->Put({}, "refused", "x")); Refused(db->Merge({}, "seed", "x"));
    Refused(db->Delete({}, "seed")); Refused(db->DeleteRange({}, "a", "z"));
    WriteBatch batch; Ok(batch.Put("batch-refused", "x")); Refused(db->Write({}, batch));
    std::unique_ptr<ColumnFamilyHandle> refused_family;
    Refused(db->CreateColumnFamily("refused-family", {}, &refused_family));
    Refused(db->DropColumnFamily(*family)); Refused(db->CompactRange());
    Refused(db->CreateCheckpoint((root / "refused-checkpoint").string()));
    Require(!std::filesystem::exists(root / "refused-checkpoint"), "refused checkpoint created output");
    Refused(db->IngestExternalFile((root / "absent-bundle").string()));
    Refused(pending->Commit()); Refused(pending->Put("extra", "x"));
    Refused(pending->Insert("extra", "x")); Refused(pending->Merge("seed", "x"));
    Refused(pending->Delete("seed"));
    const Slice untracked_keys[] = {"untracked-refused"}, untracked_values[] = {"x"};
    Refused(pending->PutUntracked(db->DefaultColumnFamily(), untracked_keys, untracked_values, 1));
    Ok(pending->RollbackToSavePoint());
    Read(*db); Read(*db, ReadOptions{snapshot});
    { auto fresh = db->GetSnapshot(); Read(*db, ReadOptions{fresh}); }
    { auto iterator = db->NewIterator(); iterator->SeekToFirst(); Require(iterator->Valid(), "latched DB iterator unavailable"); Ok(iterator->status()); }
    std::vector<uint8_t> value; Ok(pending->Get("pending", &value));
    for (auto mode : {TransactionOptions::Mode::kOptimistic, TransactionOptions::Mode::kPessimistic}) {
        TransactionOptions options; options.mode = mode;
        std::unique_ptr<Transaction> read; Ok(db->BeginTransaction({}, options, &read));
        Ok(read->Get("seed", &value)); Refused(read->Put("rejected-private", "x")); Ok(read->Rollback());
    }
    { std::unique_ptr<Transaction> read; Ok(db->BeginTransaction({}, {}, &read));
      Ok(read->Get("seed", &value)); Ok(read->Commit()); }
    Refused(db->SyncWAL()); // Captured prefix still drains, but never clears the latch.
    StatisticsSnapshot sample; Ok(CollectStatistics(*db, &sample));
    Require(sample.background_error == EIO && sample.failed_background_jobs && sample.read_only_error,
        "statistics omitted retained failure");
    Ok(independent->Put({}, "other", "ok")); Ok(independent->SyncWAL()); Ok(independent->Resume());
    fault.Release();
    Require(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready, "flush did not drain after write recovery");
    Refused(flushing.get());
    Require(Property(*db, "axiom.failed-background-jobs") == 0 &&
        Property(*db, "axiom.background-error") == EIO, "successful retry silently cleared error");
    Refused(db->Put({}, "still-refused", "x")); Refused(db->Flush());
    Ok(db->Resume()); Ok(db->Resume());
    Require(Property(*db, "axiom.read-only-error") == 0, "explicit Resume left writes stopped");
    Ok(pending->Commit()); pending.reset(); snapshot = {};
    for (const char* key : {"refused", "batch-refused", "rejected-private", "still-refused", "waited", "untracked-refused"})
        Require(db->Get({}, key, &value).IsNotFound(), "rejected mutation became visible");
    Ok(db->Put({}, "resumed", "durable")); Ok(db->SyncWAL());
    Ok(db->Close()); Require(db->Resume().code() == Status::Code::kShutdownInProgress, "Resume reopened closed DB");
    family.reset(); db.reset();
    Ok(DB::Open(background_fixture::Options(), path, &db)); Read(*db);
    Ok(db->Get({}, "pending", &value));
    Require(std::string(value.begin(), value.end()) == "commit-after-resume", "rejected commit lost private state");
    Ok(db->Get({}, "resumed", &value)); Ok(db->Close()); Ok(independent->Close());
}
void CApi(const std::filesystem::path& root) {
    struct Handles {
        axiom_options_t* options = nullptr; axiom_db_t* db = nullptr;
        axiom_transaction_t* tx = nullptr; axiom_snapshot_t* snapshot = nullptr;
        axiom_iterator_t* iterator = nullptr;
        ~Handles() { axiom_iterator_destroy(iterator); axiom_snapshot_destroy(snapshot);
            axiom_transaction_destroy(tx); axiom_destroy(db); axiom_options_destroy(options); }
    } h;
    Require(axiom_resume(nullptr).code == AXIOM_INVALID_ARGUMENT, "C null Resume accepted");
    Ok(axiom_options_create(&h.options));
    Ok(axiom_options_set_memory_budget_bytes(h.options, 8u << 20));
    Ok(axiom_options_set_memtable_bytes(h.options, 256u << 10));
    Ok(axiom_options_set_memtable_shards(h.options, 2));
    Ok(axiom_options_set_adaptive_memtable_shards(h.options, 0));
    Ok(axiom_options_set_flush_threads(h.options, 2)); Ok(axiom_options_set_compaction_threads(h.options, 2));
    Ok(axiom_options_set_k_l0(h.options, 2)); Ok(axiom_options_set_k_general(h.options, 2));
    Ok(axiom_options_set_routing_bits(h.options, 12));
    const auto path = (root / "c-api").string(); Ok(axiom_open(h.options, path.c_str(), &h.db));
    Ok(axiom_put(h.db, nullptr, nullptr, Text("seed"), Text("value")));
    Ok(axiom_transaction_begin(h.db, nullptr, nullptr, &h.tx));
    Ok(axiom_transaction_put(h.tx, nullptr, Text("pending"), Text("x")));
    background_fixture::SstWriteFault fault(path);
    auto flushing = std::async(std::launch::async, [&] { return axiom_flush(h.db); });
    background_fixture::Drain drain{fault, flushing};
    background_fixture::Wait([&] { return Property(h.db, "axiom.background-error") == EIO; }, "C flush did not latch refusal");
    Require(axiom_resume(h.db).code == AXIOM_BUSY, "C Resume cleared active failure");
    Refused(axiom_put(h.db, nullptr, nullptr, Text("refused"), Text("x")));
    Refused(axiom_transaction_commit(h.tx)); Refused(axiom_transaction_put(h.tx, nullptr, Text("extra"), Text("x")));
    axiom_buffer_t value{}; Ok(axiom_get(h.db, nullptr, nullptr, Text("seed"), &value));
    Require(value.size == 5 && !std::memcmp(value.data, "value", 5), "C read changed bytes"); axiom_buffer_free(&value);
    Ok(axiom_snapshot_create(h.db, &h.snapshot));
    Ok(axiom_iterator_create(h.db, nullptr, nullptr, &h.iterator));
    Ok(axiom_iterator_seek_to_first(h.iterator)); Require(axiom_iterator_valid(h.iterator), "C iterator unavailable");
    Ok(axiom_transaction_get(h.tx, nullptr, Text("pending"), &value)); axiom_buffer_free(&value);
    Ok(axiom_transaction_rollback(h.tx)); Refused(axiom_sync_wal(h.db));
    fault.Release();
    Require(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready, "C flush did not drain");
    Refused(flushing.get()); Require(Property(h.db, "axiom.background-error") == EIO, "C retry cleared latch");
    Ok(axiom_resume(h.db)); Ok(axiom_put(h.db, nullptr, nullptr, Text("resumed"), Text("x")));
    Ok(axiom_sync_wal(h.db)); Ok(axiom_close(h.db));
    Require(axiom_resume(h.db).code == AXIOM_SHUTDOWN_IN_PROGRESS, "C Resume reopened closed DB");
}
void OwnerAccounting(const std::filesystem::path& root) {
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), (root / "owners").string(), &db));
    auto& context = ShutdownTestPeer::Context(*db);
    {
        IoRetryJob first(context), second(context);
        { IoRetryScope scope(&context, &first); IoRetryBackoff("fixture-first", EIO, 0); }
        { IoRetryScope scope(&context, &second); IoRetryBackoff("fixture-second", ENOSPC, 0); }
        Require(Property(*db, "axiom.failed-background-jobs") == 2 &&
            Property(*db, "axiom.background-error") == EIO, "failed owners/first errno were not retained");
        first.Complete();
        Require(db->Resume().code() == Status::Code::kBusy &&
            Property(*db, "axiom.failed-background-jobs") == 1, "one completed owner cleared another failure");
        second.Complete();
        Refused(db->Put({}, "still-latched", "x"));
        Require(Property(*db, "axiom.background-error") == EIO, "owner completion cleared first error");
        Ok(db->Resume());
    }
    Ok(db->Put({}, "survives", "value")); Ok(db->SyncWAL());
    {
        IoRetryJob abandoned(context);
        IoRetryScope scope(&context, &abandoned);
        IoRetryBackoff("fixture-abandoned", EIO, 0);
    }
    Require(Property(*db, "axiom.background-recovery-requires-reopen") == 1,
        "abandoned owner was mistaken for successful completion");
    Require(db->Resume().code() == Status::Code::kIncomplete &&
        db->Resume().code() == Status::Code::kIncomplete, "Resume cleared uncertain owner publication");
    Require(db->Put({}, "must-not-publish", "x").code() == Status::Code::kIncomplete,
        "abandoned owner admitted a mutation");
    std::vector<uint8_t> value; Ok(db->Get({}, "survives", &value));
    Require(!db->Close().ok(), "Close hid abandoned background error");
    db.reset();
    Ok(DB::Open(background_fixture::Options(), (root / "owners").string(), &db));
    Ok(db->Get({}, "survives", &value));
    Require(db->Get({}, "must-not-publish", &value).IsNotFound(), "abandoned-owner refusal appeared on reopen");
    Ok(db->Resume()); Ok(db->Close());
}
void CompactionRecovery(const std::filesystem::path& root) {
    const auto path = (root / "compaction").string();
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), path, &db));
    struct Pause {
        DB& db; bool active = true;
        explicit Pause(DB& database) : db(database) {
            ShutdownTestPeer::PauseAutomatic(db, true); ShutdownTestPeer::Quiesce(db);
        }
        void Release() { if (active) { active = false; ShutdownTestPeer::PauseAutomatic(db, false); } }
        ~Pause() { Release(); }
    } pause(*db);
    const auto key = [](unsigned i) { return "key-" + std::to_string(i); };
    const auto value = [](unsigned i) { return i % 17 == 0 ? std::string() : std::string(128, static_cast<char>('a' + i % 26)); };
    const auto model = [&] {
        std::vector<uint8_t> got;
        for (unsigned i = 0; i != 128; ++i) {
            const auto status = db->Get({}, key(i), &got);
            if (i % 31 == 0) Require(status.IsNotFound(), "compaction revived a deleted key");
            else { Ok(status); Require(std::string(got.begin(), got.end()) == value(i), "compaction changed acknowledged model"); }
        }
    };
    for (unsigned round = 0; round != 2; ++round) {
        for (unsigned i = round * 64; i != (round + 1) * 64; ++i) {
            Ok(db->Put({}, key(i), value(i)));
            if (i % 31 == 0) Ok(db->Delete({}, key(i)));
        }
        Ok(db->Flush());
    }
    Require(ShutdownTestPeer::CompleteL0Generation(*db), "compaction fixture has no complete automatic cohort");
    // Both flushes are complete before arming. Only the real automatic
    // compaction worker can now encounter this retained output-page refusal.
    background_fixture::SstWriteFault fault(path);
    pause.Release();
    background_fixture::Wait([&] { return Property(*db, "axiom.background-error") == EIO; }, "compaction did not latch output refusal");
    Require(fault.refused.load() && Property(*db, "axiom.failed-background-jobs") > 0,
        "compaction output retry did not retain coordinator ownership");
    Require(db->Resume().code() == Status::Code::kBusy, "Resume cleared in-flight compaction error");
    Refused(db->Put({}, "compaction-refused", "x")); model();
    fault.Release();
    background_fixture::Wait([&] { return Property(*db, "axiom.failed-background-jobs") == 0; }, "compaction retained failed owner after retry");
    ShutdownTestPeer::Quiesce(*db);
    Require(Property(*db, "axiom.background-error") == EIO &&
        Property(*db, "axiom.background-recovery-requires-reopen") == 0, "compaction success lost latch or abandoned publication");
    Refused(db->Put({}, "compaction-still-refused", "x")); model();
    Ok(db->Resume()); Ok(db->Put({}, "compaction-resumed", "durable")); Ok(db->SyncWAL());
    Ok(db->Close()); db.reset();
    Ok(DB::Open(background_fixture::Options(), path, &db)); model();
    std::vector<uint8_t> got;
    Require(db->Get({}, "compaction-refused", &got).IsNotFound() &&
        db->Get({}, "compaction-still-refused", &got).IsNotFound(), "rejected compaction-era write reappeared");
    Ok(db->Get({}, "compaction-resumed", &got));
    Require(std::string(got.begin(), got.end()) == "durable", "resumed write did not survive reopen");
    Ok(db->Close());
}
} // namespace
int main() {
    char path[] = "/tmp/axiom-background-api-XXXXXX";
    if (!mkdtemp(path)) return 2;
    try { Public(path); CApi(path); OwnerAccounting(path); CompactionRecovery(path); std::filesystem::remove_all(path);
        std::cout << "PASS retained-page background recovery, public/C write admission, reads and explicit Resume\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " fixture=" << path << '\n'; return 1; }
}
