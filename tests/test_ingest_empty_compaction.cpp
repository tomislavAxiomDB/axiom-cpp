#include "axiom/db.h"
#include "axiom/sst_file_writer.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error(why);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
Options Fixture(bool wal) {
    // Existing correctness geometry, separate from representative settings.
    Options options; options.disable_wal = !wal; options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
void WriteRange(const fs::path& path) {
    fs::create_directories(path.parent_path());
    bool emitted = false;
    Ok(SstFileWriter::Write({}, path.string(), [&](auto* record, bool* end) {
        if (emitted) { *end = true; return Status{}; }
        emitted = true; record->type = SstFileWriter::Record::Type::kDeleteRange;
        record->key = "m"; record->value = "zz";
        return Status{};
    }));
}
void Check(DB& db, const Model& model, const ReadOptions& read = {}) {
    auto cursor = db.NewIterator(read); cursor->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "point history differs");
        Require(cursor->Valid() && cursor->key().ToString() == key &&
                cursor->value().ToString() == expected, "iterator history differs");
        cursor->Next();
    }
    Require(!cursor->Valid(), "unexpected point after empty compaction"); Ok(cursor->status());
}
void RetainedEmptyCohorts(const fs::path& root, bool wal) {
    WriteRange(root / "source");
    const auto options = Fixture(wal);
    std::unique_ptr<DB> db; Ok(DB::Open(options, (root / "db").string(), &db));
    ReadOptions empty; empty.snapshot = db->GetSnapshot();
    Require(static_cast<bool>(empty.snapshot), "empty snapshot creation failed");
    std::unique_ptr<Transaction> transaction;
    Ok(db->BeginTransaction({}, {}, &transaction));
    std::vector<uint8_t> value;
    Require(transaction->Get("r", &value).IsNotFound(), "fixture was not empty");
    Ok(transaction->Put("r", "conflicting"));

    // A zero-boundary reader and WAL coverage can both require retention even
    // though these inputs contain no point records/routes. Repeated promotion
    // also encounters the physically empty SST emitted by an earlier merge.
    for (int i = 0; i < 3; ++i) {
        Ok(db->IngestExternalFile((root / "source").string()));
        Ok(db->CompactRange());
        Check(*db, {}); Check(*db, {}, empty);
        Require(db->Get({}, "r", &value).IsNotFound(), "range-only input produced a point");
    }
    Require(transaction->Commit().IsBusy(), "empty compaction discarded a required range conflict");
    Ok(transaction->Rollback()); transaction.reset(); empty = {};
    Ok(db->CompactRange()); // Marker GC may leave a completely empty SST.
    Ok(db->IngestExternalFile((root / "source").string()));
    Ok(db->CompactRange()); Check(*db, {});

    // The empty-stream exception must never discard point versions pinned by
    // an older reader, including when a newer range covers the complete run.
    Ok(db->Put({}, "a", "outside")); Ok(db->Put({}, "r", "old"));
    ReadOptions old; old.snapshot = db->GetSnapshot();
    Require(static_cast<bool>(old.snapshot), "point snapshot creation failed");
    Ok(db->IngestExternalFile((root / "source").string()));
    Ok(db->CompactRange()); Check(*db, {{"a", "outside"}});
    Check(*db, {{"a", "outside"}, {"r", "old"}}, old);
    Ok(db->Put({}, "r", "new")); Ok(db->CompactRange());
    Check(*db, {{"a", "outside"}, {"r", "new"}});
    Check(*db, {{"a", "outside"}, {"r", "old"}}, old);
    old = {}; Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    Ok(DB::Open(options, (root / "db").string(), &db));
    Check(*db, {{"a", "outside"}, {"r", "new"}}); Ok(db->Close());
}
void EmptyCommitRecovery(const fs::path& root, bool after) {
    WriteRange(root / "source");
    const auto child = fork(); Require(child >= 0, "fork failed");
    if (child == 0) {
        try {
            std::unique_ptr<DB> db; Ok(DB::Open(Fixture(true), (root / "db").string(), &db));
            ReadOptions empty; empty.snapshot = db->GetSnapshot();
            if (setenv(after ? "AXIOM_RANGE_DELETE_CRASH_AFTER_REGISTRATION" :
                               "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION", "1", 1) != 0) _exit(96);
            Ok(db->IngestExternalFile((root / "source").string()));
            Ok(db->CompactRange());
            _exit(97); // The retained, point-free cohort must reach the hook.
        } catch (...) { _exit(98); }
    }
    int status = 0; Require(waitpid(child, &status, 0) == child, "waitpid failed");
    Require(WIFEXITED(status) && WEXITSTATUS(status) == (after ? 88 : 87),
            "empty-output crash boundary was not reached");
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(true), (root / "db").string(), &db));
    Check(*db, {}); Ok(db->Put({}, "r", "after-recovery")); Ok(db->CompactRange());
    Check(*db, {{"r", "after-recovery"}}); Ok(db->Close()); db.reset();
    Ok(DB::Open(Fixture(true), (root / "db").string(), &db));
    Check(*db, {{"r", "after-recovery"}}); Ok(db->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-ingest-empty-compaction-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        RetainedEmptyCohorts(root / "wal", true);
        RetainedEmptyCohorts(root / "nowal", false);
        EmptyCommitRecovery(root / "before-registration", false);
        EmptyCommitRecovery(root / "after-registration", true);
        fs::remove_all(root);
        std::cout << "PASS retained range-only/empty compaction, point history and commit recovery\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
