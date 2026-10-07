#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "external_run.h"
#include "storage_io.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <mutex>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct IngestTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) { db.SetIngestTestHook(std::move(hook)); }
};
}
namespace {
using namespace std::chrono_literals;
using Kind = axiom::SstFileWriter::Record::Type;
struct Row { Kind type; std::string key, value; };
using Model = std::map<std::string, std::string>;
void Require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Existing bounded correctness profile; never used for benchmarks.
    axiom::Options o; o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    return o;
}
void Write(const std::string& path, const std::vector<Row>& rows, const axiom::SstFileOptions& options = {}) {
    size_t at = 0;
    Ok(axiom::SstFileWriter::Write(options, path, [&](auto* record, bool* end) {
        if (at == rows.size()) { *end = true; return axiom::Status{}; }
        const auto& row = rows[at++]; record->type = row.type; record->key = row.key; record->value = row.value;
        return axiom::Status{};
    }));
}
const Model old{{"a", "old-a"}, {"b", "old-b"}, {"c", "old-c"}, {"d", "old-d"}, {"e", "old-e"}, {"f", "old-f"}};
const std::vector<Row> input{{Kind::kPut, "", ""}, {Kind::kPut, "a", "new-a"}, {Kind::kDelete, "b", ""},
    {Kind::kDeleteRange, "c", "e"}, {Kind::kPut, "d", "inside"}, {Kind::kPut, "f", ""}};
const Model imported{{"", ""}, {"a", "new-a"}, {"d", "inside"}, {"e", "old-e"}, {"f", ""}};
void Seed(axiom::DB& db) { for (const auto& [key, value] : old) Ok(db.Put({}, key, value)); }
void Check(axiom::DB& db, const Model& model, const axiom::ReadOptions& read = {}) {
    auto iterator = db.NewIterator(read); iterator->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "ingest point mismatch for " + key);
        Require(iterator->Valid() && iterator->key().ToString() == key && iterator->value().ToString() == expected,
                "ingest forward iterator mismatch"); iterator->Next();
    }
    Require(!iterator->Valid(), "ingest iterator has extra keys"); Ok(iterator->status());
    iterator->SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        Require(iterator->Valid() && iterator->key().ToString() == it->first && iterator->value().ToString() == it->second,
                "ingest reverse iterator mismatch"); iterator->Prev();
    }
    Require(!iterator->Valid(), "ingest reverse iterator has extra keys"); Ok(iterator->status());
    for (const auto& [key, value] : old) if (!model.count(key)) {
        std::vector<uint8_t> found; Require(db.Get(read, key, &found).IsNotFound(), "ingest tombstone was ignored");
    }
}
void Semantics(const std::string& root) {
    const auto source = root + "/source", path = root + "/db";
    Write(source, input);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db)); Seed(*db);
    axiom::ReadOptions read; read.snapshot = db->GetSnapshot();
    Ok(db->IngestExternalFile(source)); Check(*db, imported); Check(*db, old, read);
    uint64_t sequence = 0;
    for (const auto& key : {"", "a", "d", "f"}) {
        std::vector<uint8_t> value; uint64_t current;
        Ok(db->GetWithSeq({}, key, &value, &current));
        if (!sequence) sequence = current;
        Require(sequence == current, "ingest did not assign one sequence");
    }
    Ok(db->Put({}, "c", "after")); auto after = imported; after["c"] = "after";
    Check(*db, after); Check(*db, old, read);
    read = {}; Ok(db->CompactRange()); Check(*db, after);
    Ok(db->Close()); db.reset(); Ok(axiom::DB::Open(options, path, &db)); Check(*db, after);
    Ok(db->IngestExternalFile(source)); Check(*db, imported);
    Write(root + "/empty", {}); Ok(db->IngestExternalFile(root + "/empty")); Check(*db, imported);
    Write(root + "/range", {{Kind::kDeleteRange, "", "z"}});
    Ok(db->IngestExternalFile(root + "/range")); Check(*db, {}); Ok(db->CompactRange());
    Ok(db->Close()); db.reset(); Ok(axiom::DB::Open(options, path, &db)); Check(*db, {}); Ok(db->Close());
}
void Concurrency(const std::string& root) {
    Write(root + "/source", input);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, root + "/db", &db)); Seed(*db);
    std::unique_ptr<axiom::ColumnFamilyHandle> other; Ok(db->CreateColumnFamily("independent", {}, &other));
    axiom::ReadOptions old_read; old_read.snapshot = db->GetSnapshot();
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    std::unique_ptr<axiom::Transaction> txn; Ok(db->BeginTransaction(no_wait, {}, &txn));
    std::vector<uint8_t> value; Ok(txn->GetForUpdate("a", &value));
    axiom::TransactionOptions serial; serial.serializable = true;
    std::unique_ptr<axiom::Transaction> reader; Ok(db->BeginTransaction(no_wait, serial, &reader));
    auto range = reader->NewIterator(); range->SeekToFirst(); Require(range->Valid(), "serializable ingest fixture is empty");
    std::mutex mutex; std::condition_variable changed; bool reached = false, release = false;
    axiom::IngestTestPeer::Hook(*db, [&](const char* phase) {
        if (std::string_view(phase) != "before_commit") return;
        std::unique_lock<std::mutex> lock(mutex); reached = true; changed.notify_all();
        changed.wait(lock, [&] { return release; });
    });
    auto ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile(root + "/source"); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        Require(changed.wait_for(lock, 5s, [&] { return reached; }), "ingest did not reach publication pause");
    }
    // Always release the paused writer before assertions can unwind futures.
    const auto point = db->Get({}, "a", &value);
    const bool old_visible = point.ok() && std::string(value.begin(), value.end()) == "old-a";
    const auto independent = db->Put({}, *other, "progress", "yes");
    const auto conflict = db->Put(no_wait, "a", "blocked");
    const auto validation = txn->Commit();
    const auto range_validation = reader->Commit();
    Check(*db, old, old_read);
    auto snapshot = std::async(std::launch::async, [&] { return db->GetSnapshot(); });
    const bool waits = snapshot.wait_for(25ms) == std::future_status::timeout;
    { std::lock_guard<std::mutex> lock(mutex); release = true; changed.notify_all(); }
    Ok(ingest.get()); const auto captured = snapshot.get();
    Require(old_visible && independent.ok() && conflict.IsBusy() && validation.IsBusy() && range_validation.IsBusy() && waits,
            "ingest exposed partial data or blocked independent work");
    axiom::IngestTestPeer::Hook(*db, {});
    Check(*db, imported); Check(*db, old, old_read); Check(*db, imported, {captured});
    Require(txn->Commit().IsBusy(), "ingest escaped optimistic validation"); Ok(txn->Rollback());
    Require(reader->Commit().IsBusy(), "ingest escaped serializable range validation"); Ok(reader->Rollback());
    Ok(db->Put({}, "a", "newer")); Ok(db->Close());
}
void Rejections(const std::string& root) {
    Write(root + "/source", input);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, root + "/db", &db)); Seed(*db);
    axiom::IngestTestPeer::Hook(*db, [](const char* phase) {
        if (std::string_view(phase) == "before_commit") throw std::runtime_error("injected precommit failure");
    });
    Require(db->IngestExternalFile(root + "/source").IsCorruption(), "precommit error was lost"); Check(*db, old);
    axiom::IngestTestPeer::Hook(*db, {});
    Ok(db->IngestExternalFile(root + "/source")); Check(*db, imported);
    std::unique_ptr<axiom::ColumnFamilyHandle> other; Ok(db->CreateColumnFamily("other", {}, &other));
    Require(db->IngestExternalFile(*other, root + "/source").IsInvalidArgument(), "ingest accepted foreign family bytes");
    axiom::SstFileOptions cf; cf.column_family_id = other->id();
    Write(root + "/family", {{Kind::kPut, "key", "value"}}, cf);
    Ok(db->IngestExternalFile(*other, root + "/family"));
    std::vector<uint8_t> value; Ok(db->Get({}, *other, "key", &value));
    Require(std::string(value.begin(), value.end()) == "value", "family ingest failed");
    axiom::TransactionOptions pessimistic; pessimistic.mode = axiom::TransactionOptions::Mode::kPessimistic;
    std::unique_ptr<axiom::Transaction> txn; Ok(db->BeginTransaction({}, pessimistic, &txn)); Ok(txn->GetForUpdate("a", &value));
    axiom::IngestOptions immediate; immediate.no_wait = true;
    Require(db->IngestExternalFile(root + "/source", immediate).IsBusy(), "ingest bypassed pessimistic owner");
    Ok(txn->Rollback());
    axiom::ExternalRun manifest; Ok(axiom::ExternalRun::Load(root + "/source", &manifest));
    const auto corrupt = root + "/source/" + manifest.files.front().name;
    const int fd = axiom::storage::open(corrupt.c_str(), O_WRONLY);
    Require(fd >= 0 && axiom::storage::pwrite(fd, "damage", 6, 0) == 6 && axiom::storage::close(fd) == 0, "cannot corrupt ingest fixture");
    Require(db->IngestExternalFile(root + "/source").IsCorruption(), "ingest accepted corrupt input"); Check(*db, imported); Ok(db->Close());
}
void CrashCases(const std::string& root) {
    Write(root + "/source", input);
    for (bool committed : {false, true}) {
        const auto path = root + (committed ? "/after" : "/before");
        auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db)); Seed(*db); Ok(db->Close()); db.reset();
        const pid_t child = fork(); Require(child >= 0, "cannot fork ingest crash test");
        if (child == 0) {
            std::unique_ptr<axiom::DB> writer;
            if (!axiom::DB::Open(options, path, &writer).ok()) _exit(90);
            setenv(committed ? "AXIOM_CRASH_INGEST_AFTER_COMMIT" : "AXIOM_CRASH_INGEST_BEFORE_COMMIT", "1", 1);
            (void)writer->IngestExternalFile(root + "/source"); _exit(91);
        }
        int status = 0; Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 87,
                                "ingest crash point was not reached");
        Ok(axiom::DB::Open(options, path, &db)); Check(*db, committed ? imported : old);
        Ok(db->IngestExternalFile(root + "/source")); Check(*db, imported); Ok(db->Close());
    }
}
std::string Number(size_t i) {
    std::string result(4, '\0');
    for (unsigned b = 0; b < 4; ++b) result[3 - b] = static_cast<char>(i >> (8 * b));
    return result;
}
std::string Payload(size_t i) { return std::string(i == 65537 ? (1u << 20) + 8193 : 900, static_cast<char>(i % 251)); }
void Large(const std::string& root) {
    constexpr size_t rows = 100000;
    size_t at = 0; std::string key, value;
    axiom::ExternalFileInfo info;
    Ok(axiom::SstFileWriter::Write({}, root + "/source", [&](auto* record, bool* end) {
        if (at == rows) { *end = true; return axiom::Status{}; }
        key = Number(at); value = Payload(at++); record->key = key; record->value = value; return axiom::Status{};
    }, &info));
    Require(info.data_bytes > (64u << 20), "ingest large fixture did not cross an SST");
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->IngestExternalFile(root + "/source"));
    auto cursor = db->NewIterator(); cursor->SeekToFirst();
    for (size_t i = 0; i < rows; ++i) {
        Require(cursor->Valid() && cursor->key().ToString() == Number(i) && cursor->value().ToString() == Payload(i),
                "ingest multi-SST iteration mismatch at " + std::to_string(i)); cursor->Next();
    }
    Require(!cursor->Valid(), "ingest multi-SST extra records"); Ok(cursor->status()); cursor.reset();
    Ok(db->Close()); db.reset(); Ok(axiom::DB::Open(options, root + "/db", &db));
    for (size_t i : {0u, 65535u, 65536u, 65537u, 65538u, 73500u, 99999u}) {
        std::vector<uint8_t> actual; Ok(db->Get({}, Number(i), &actual));
        Require(std::string(actual.begin(), actual.end()) == Payload(i), "ingest large reopen mismatch");
    }
    Ok(db->Close());
}
struct Clock final : axiom::Clock {
    std::atomic<uint64_t> now{10000000};
    uint64_t NowMicros() const noexcept override { return now.load(); }
};
void Ttl(const std::string& root) {
    auto clock = std::make_shared<Clock>();
    axiom::SstFileOptions writer; writer.clock = clock; writer.ttl_seconds = 5;
    Write(root + "/source", {{Kind::kPut, "ttl", "original timestamp"}}, writer);
    auto options = Fixture(); options.clock = clock; options.ttl_seconds["default"] = 5;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, root + "/db", &db));
    clock->now = 12000000; Ok(db->IngestExternalFile(root + "/source"));
    axiom::ReadOptions captured; captured.snapshot = db->GetSnapshot();
    std::vector<uint8_t> value; Ok(db->Get({}, "ttl", &value));
    clock->now = 15000000;
    Require(db->Get({}, "ttl", &value).IsNotFound(), "ingest restarted TTL at publication time");
    Ok(db->Get(captured, "ttl", &value));
    Require(std::string(value.begin(), value.end()) == "original timestamp", "ingest TTL snapshot changed");
    captured = {}; Ok(db->CompactRange()); Ok(db->Close());
    auto plain = Fixture(); Ok(axiom::DB::Open(plain, root + "/plain", &db));
    Require(db->IngestExternalFile(root + "/source").IsInvalidArgument(), "TTL ingest into raw family accepted"); Ok(db->Close());
}
void CommitError(const std::string& root) {
    Write(root + "/source", input);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, root + "/db", &db)); Seed(*db);
    axiom::IngestTestPeer::Hook(*db, [](const char* phase) {
        if (std::string_view(phase) == "after_commit") throw std::runtime_error("injected postcommit failure");
    });
    const auto imported_status = db->IngestExternalFile(root + "/source");
    Require(imported_status.code() == axiom::Status::Code::kIncomplete, "postcommit error was presented as rollback");
    std::vector<uint8_t> value;
    Require(db->Get({}, "a", &value).code() == axiom::Status::Code::kIncomplete &&
        db->Put({}, "a", "must not publish").code() == axiom::Status::Code::kIncomplete,
        "database remained writable after an uncertain publication");
    Ok(db->Close()); db.reset(); Ok(axiom::DB::Open(options, root + "/db", &db)); Check(*db, imported); Ok(db->Close());
    options.disable_wal = false;
    Ok(axiom::DB::Open(options, root + "/wal", &db)); Seed(*db);
    Ok(db->IngestExternalFile(root + "/source")); Check(*db, imported); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, root + "/wal", &db)); Check(*db, imported); Ok(db->Close());
}
}
int main() {
    const auto root = std::filesystem::temp_directory_path() / ("axiom-ingest-" + std::to_string(getpid()));
    for (const char* name : {"semantics", "concurrency", "reject", "crash", "large", "ttl", "commit_error"}) std::filesystem::create_directories(root / name);
    try {
        Semantics((root / "semantics").string()); Concurrency((root / "concurrency").string());
        Rejections((root / "reject").string()); CrashCases((root / "crash").string());
        Large((root / "large").string()); Ttl((root / "ttl").string());
        CommitError((root / "commit_error").string());
        std::cout << "PASS atomic ingest, snapshots, sequences, deletion, conflicts, rollback and crash publication\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1; }
}
