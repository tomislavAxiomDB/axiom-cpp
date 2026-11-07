#include "axiom/db.h"
#include "axiom/sst_file_writer.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
struct IngestTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) { db.SetIngestTestHook(std::move(hook)); }
};
}
namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace axiom;
using Kind = SstFileWriter::Record::Type;
struct Row { Kind kind; std::string key, value; };
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
Options Fixture() {
    // Existing isolated correctness geometry, not a benchmark configuration.
    Options options; options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
void WriteBundle(const fs::path& path, const std::vector<Row>& rows) {
    fs::create_directories(path.parent_path());
    size_t at = 0;
    Ok(SstFileWriter::Write({}, path.string(), [&](SstFileWriter::Record* record, bool* end) {
        if (at == rows.size()) { *end = true; return Status{}; }
        const auto& row = rows[at++]; record->type = row.kind; record->key = row.key; record->value = row.value;
        return Status{};
    }));
}
void Check(DB& db, const Model& expected, const ReadOptions& read = {}) {
    auto cursor = db.NewIterator(read); cursor->SeekToFirst();
    for (const auto& [key, value] : expected) {
        std::vector<uint8_t> actual; Ok(db.Get(read, key, &actual));
        Require(std::string(actual.begin(), actual.end()) == value, "point value differs from expected ingest history");
        Require(cursor->Valid() && cursor->key().ToString() == key && cursor->value().ToString() == value,
                "iterator differs from expected ingest history");
        cursor->Next();
    }
    Require(!cursor->Valid(), "unexpected key after ingest"); Ok(cursor->status());
}
struct Gate {
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> done{false};
    void Release() { if (!done.exchange(true)) release.set_value(); }
};
struct ReleaseGate {
    std::shared_ptr<Gate> gate;
    ~ReleaseGate() { gate->Release(); }
};
void Install(DB& db, const std::shared_ptr<Gate>& gate, bool fail = false) {
    IngestTestPeer::Hook(db, [gate, fail](const char* phase) {
        if (std::string_view(phase) != "before_commit") return;
        gate->entered.set_value(); gate->released.wait();
        if (fail) throw std::runtime_error("injected ingest rollback");
    });
}
std::unique_ptr<Transaction> Begin(DB& db, bool pessimistic = false, bool no_slowdown = true) {
    WriteOptions writes; writes.no_slowdown = no_slowdown; writes.lock_timeout_ms = 0;
    TransactionOptions options; options.lock_timeout_ms = 0;
    if (pessimistic) options.mode = TransactionOptions::Mode::kPessimistic;
    std::unique_ptr<Transaction> tx; Ok(db.BeginTransaction(writes, options, &tx)); return tx;
}
void ProgressAndRollback(const fs::path& root, bool fail, bool wal) {
    const auto source = root / "source", path = root / "db";
    WriteBundle(source, {{Kind::kPut, "m", "imported"}, {Kind::kDelete, "n", ""},
        {Kind::kDeleteRange, "p", "t"}, {Kind::kPut, "q", "inside-range"}, {Kind::kPut, "w", "last"}});
    auto options = Fixture(); options.disable_wal = !wal;
    std::unique_ptr<DB> db; Ok(DB::Open(options, path.string(), &db));
    const Model initial{{"d", "old-d"}, {"h", "unchanged"}, {"l", "old-l"}, {"m", "old-m"}, {"n", "old-n"},
        {"p", "old-p"}, {"q", "old-q"}, {"r", "old-r"}, {"t", "old-t"}, {"w", "old-w"}, {"z", "old-z"}};
    for (const auto& [key, value] : initial) Ok(db->Put({}, key, value));
    ReadOptions old; old.snapshot = db->GetSnapshot();
    // Begin before ingest reserves its sequence: a new snapshot deliberately
    // waits for that prefix, whereas an independent pre-existing txn can commit.
    auto outside = Begin(*db, false, false), inside = Begin(*db);
    Ok(outside->Put("f", "transaction")); Ok(inside->Put("m", "must-not-publish"));
    auto pessimistic = Begin(*db, true);
    std::vector<uint8_t> value;
    Require(pessimistic->GetForUpdate("0-outside", &value).IsNotFound(), "unexpected ownership fixture value");
    auto gate = std::make_shared<Gate>(); Install(*db, gate, fail);
    IngestOptions ingest_options; ingest_options.no_wait = true; ingest_options.lock_timeout_ms = 0;
    std::future<void> mutations;
    auto ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile(source.string(), ingest_options); });
    ReleaseGate release{gate}; // Always releases before either future can join.
    Require(gate->entered.get_future().wait_for(5s) == std::future_status::ready,
            "ingest did not reach publication while a same-family outside key was owned");
    WriteOptions no_wait; no_wait.no_slowdown = true; no_wait.lock_timeout_ms = 0;
    const std::string upper("w\0", 2);
    mutations = std::async(std::launch::async, [&] {
        // Permit ordinary memory/flush admission. Exact-key ownership has a
        // zero timeout; its independence is separate from pipeline capacity.
        WriteOptions progress; progress.lock_timeout_ms = 0;
        Ok(db->Put(progress, "a", "point"));
        Ok(db->Put(progress, upper, "exact-exclusive-end"));
        WriteBatch independent; Ok(independent.Put("b", "batch-b")); Ok(independent.Put("c", "batch-c"));
        Ok(db->Write(progress, independent));
        Ok(db->DeleteRange(progress, "l", "m")); // The lower endpoint itself is excluded.
        Ok(outside->Commit());
    });
    const bool progressed = mutations.wait_for(5s) == std::future_status::ready;
    if (!progressed) gate->Release();
    mutations.get(); Require(progressed, "same-family outside writes waited for import publication");
    Require(db->Put(no_wait, "m", "blocked").IsBusy(), "overlapping point bypassed import owner");
    Require(db->Put(no_wait, "w", "blocked").IsBusy(), "last imported point was not owned");
    Require(db->DeleteRange(no_wait, "l", "n").IsBusy(), "crossing range bypassed import owner");
    Require(db->DeleteRange(no_wait, "p", "t").IsBusy(), "imported tombstone range was not owned");
    WriteBatch crossing; Ok(crossing.Put("h", "partial")); Ok(crossing.Put("m", "blocked"));
    Require(db->Write(no_wait, crossing).IsBusy(), "crossing batch bypassed import owner");
    Require(inside->Commit().IsBusy(), "conflicting transaction bypassed import owner");
    Ok(db->Get({}, "h", &value));
    Require(std::string(value.begin(), value.end()) == "unchanged", "rejected batch partially published outside import");
    Ok(db->Get({}, "m", &value));
    Require(std::string(value.begin(), value.end()) == "old-m", "uncommitted import became visible");
    Check(*db, initial, old);
    gate->Release(); const auto status = ingest.get(); IngestTestPeer::Hook(*db, {});
    if (fail) Require(status.IsCorruption(), "precommit failure did not roll back"); else Ok(status);
    Model expected = initial;
    if (!fail) {
        expected["m"] = "imported"; expected.erase("n"); expected.erase("p"); expected.erase("r");
        expected["q"] = "inside-range"; expected["w"] = "last";
    }
    expected["a"] = "point"; expected["b"] = "batch-b"; expected["c"] = "batch-c";
    expected["f"] = "transaction"; expected[upper] = "exact-exclusive-end"; expected.erase("l");
    Check(*db, expected); Check(*db, initial, old);
    if (!fail) {
        uint64_t imported = 0, later = 0;
        Ok(db->GetWithSeq({}, "m", &value, &imported)); Ok(db->GetWithSeq({}, upper, &value, &later));
        Require(later > imported, "independent writer did not follow the import sequence");
        Require(inside->Commit().IsBusy(), "committed ingest escaped transaction conflict validation");
    }
    Ok(inside->Rollback()); Ok(pessimistic->Rollback()); old = {};
    Ok(db->Close()); db.reset();
    Ok(DB::Open(options, path.string(), &db)); Check(*db, expected); Ok(db->Close());
}
void Endpoints(const fs::path& root) {
    struct Case { std::string name; std::vector<Row> rows; std::string inside, outside, below; };
    const std::vector<Case> cases{
        {"range-only", {{Kind::kDeleteRange, "m", "zz"}}, "z", "zz", "l"},
        {"range-end", {{Kind::kPut, "m", "first"}, {Kind::kDeleteRange, "n", "z"},
                       {Kind::kPut, "p", "inside"}}, "x", "z", "l"},
        {"binary", {{Kind::kPut, std::string("\0", 1), "zero"}, {Kind::kPut, std::string("\xff", 1), "high"}},
                   std::string("\xff", 1), std::string("\xff\0", 2), ""},
        {"empty-key", {{Kind::kPut, "", "empty"}}, "", std::string("\0", 1), "z"}
    };
    for (const auto& test : cases) {
        const auto path = root / test.name;
        WriteBundle(path / "source", test.rows);
        std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), (path / "db").string(), &db));
        auto owner = Begin(*db, true); std::vector<uint8_t> value;
        Require(owner->GetForUpdate(test.inside, &value).IsNotFound(), "unexpected endpoint fixture key");
        IngestOptions ingest_options; ingest_options.no_wait = true; ingest_options.lock_timeout_ms = 0;
        Require(db->IngestExternalFile((path / "source").string(), ingest_options).IsBusy(),
                "ingest bypassed an owner inside a point/range hull");
        Ok(owner->Rollback());
        auto gate = std::make_shared<Gate>(); Install(*db, gate);
        std::future<void> mutations;
        auto ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile((path / "source").string()); });
        ReleaseGate release{gate};
        Require(gate->entered.get_future().wait_for(5s) == std::future_status::ready, "endpoint ingest did not reach hold");
        WriteOptions no_wait; no_wait.no_slowdown = true;
        Require(db->Put(no_wait, test.inside, "blocked").IsBusy(), "hull omitted a point or range endpoint");
        mutations = std::async(std::launch::async, [&] {
            WriteOptions progress; progress.lock_timeout_ms = 0;
            Ok(db->Put(progress, test.outside, "outside"));
            Ok(db->Put(progress, test.below, "below-or-independent"));
        });
        const bool progressed = mutations.wait_for(5s) == std::future_status::ready;
        if (!progressed) gate->Release();
        mutations.get(); Require(progressed, "endpoint outside writes waited for import publication");
        gate->Release(); Ok(ingest.get()); IngestTestPeer::Hook(*db, {});
        Ok(db->Get({}, test.outside, &value));
        Require(std::string(value.begin(), value.end()) == "outside", "exclusive-end write was lost");
        Ok(db->Get({}, test.below, &value));
        Require(std::string(value.begin(), value.end()) == "below-or-independent", "outside-hull write was lost");
        Ok(db->Close()); db.reset();
        Ok(DB::Open(Fixture(), (path / "db").string(), &db));
        Ok(db->Get({}, test.outside, &value));
        Require(std::string(value.begin(), value.end()) == "outside", "reopen lost exclusive-end write");
        Ok(db->Close());
    }
}
}
int main() {
    char pattern[] = "/tmp/axiom-ingest-concurrency-XXXXXX";
    const auto* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        ProgressAndRollback(root / "commit-wal", false, true);
        ProgressAndRollback(root / "rollback-wal", true, true);
        ProgressAndRollback(root / "commit-nowal", false, false);
        Endpoints(root / "endpoints");
        fs::remove_all(root);
        std::cout << "PASS ingest hull ownership, independent same-family writes, endpoints, rollback and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
