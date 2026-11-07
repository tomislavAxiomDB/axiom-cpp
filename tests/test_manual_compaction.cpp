#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "bucket_id_allocator.h"
#include "bucket_metadata.h"
#include "physical_run_files.h"
#include "sorted_run_reader.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <sys/wait.h>
#include <unistd.h>

namespace {
void Require(bool ok, const std::string& reason) { if (!ok) throw std::runtime_error(reason); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // The existing correctness fixture is separate from benchmark profiles.
    axiom::Options o; o.disable_wal = !axiom::test::feature_wal_enabled; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    return o;
}
std::string Key(size_t n) { return std::string(1, static_cast<char>(n)); }
using Model = std::map<std::string, std::string>;
void Check(axiom::DB& db, const Model& model, const axiom::ReadOptions& read = {}) {
    auto cursor = db.NewIterator(read); cursor->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "manual point value mismatch");
        Require(cursor->Valid() && cursor->key().ToString() == key && cursor->value().ToString() == expected,
                "manual iterator value mismatch"); cursor->Next();
    }
    Require(!cursor->Valid(), "manual iterator retained deleted key"); Ok(cursor->status());
}
size_t PhysicalRecords(const std::string& path) {
    // Inspect only after close; allocator recovery never races live writers.
    axiom::BucketIdAllocator ids(path, 65535); std::error_code error;
    Require(ids.Load(error), "cannot inspect manual output"); size_t records = 0;
    for (const auto& id : ids.GetRecencyOrder()) {
        axiom::BucketMetadata md; Require(!md.load_from_disk(path, id), "cannot read manual metadata");
        Require(!md.range_tombstones, "manual bottom retained range markers");
        if (md.sstable_ids.empty()) continue;
        std::vector<std::string> files;
        for (auto sid : md.sstable_ids) files.push_back(axiom::SstablePath(path, id, sid, md.file_number));
        axiom::SortedRunReader reader;
        Require(reader.Open(files, path + "/" + id + ".vpmeta", false, 0, false), "cannot read manual records");
        std::vector<uint8_t> key, value;
        while (reader.Next(key, value)) {
            Require(reader.LastType() == axiom::RecordType::kPut, "manual bottom retained a tombstone");
            ++records;
        }
        Require(!reader.Status() && !md.range_tombstones, "manual bottom retained range markers or corrupt bytes");
    }
    return records;
}
void Semantics(const std::string& path) {
    auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    Model old, current;
    for (size_t i = 0; i < 256; ++i) { old[Key(i)] = std::string(64, static_cast<char>(i)); Ok(db->Put({}, Key(i), old[Key(i)])); }
    auto snapshot = db->GetSnapshot(); axiom::ReadOptions pinned; pinned.snapshot = snapshot;
    current = old;
    for (size_t i = 0; i < 64; ++i) { Ok(db->Delete({}, Key(i))); current.erase(Key(i)); }
    Ok(db->DeleteRange({}, Key(80), Key(160)));
    for (size_t i = 80; i < 160; ++i) current.erase(Key(i));
    Ok(db->Put({}, Key(100), "newer")); current[Key(100)] = "newer";
    Ok(db->CompactRange()); Check(*db, old, pinned); Check(*db, current);
    snapshot = {}; pinned = {};
    Ok(db->CompactRange()); Check(*db, current);
    Ok(db->CompactRange(Key(255), Key(255)));
    Require(db->CompactRange(Key(255), Key(0)).IsInvalidArgument(), "manual reversed bounds accepted");
    Require(db->CompactRange(axiom::Slice(nullptr, 1), {}).IsInvalidArgument(), "invalid manual bound accepted");
    Ok(db->Close()); db.reset();
    Require(PhysicalRecords(path) == current.size(), "manual compaction failed physical version reclamation");
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, current);
    Ok(db->DeleteRange({}, "", std::string(2, static_cast<char>(255))));
    Ok(db->CompactRange()); Check(*db, {}); Ok(db->Close()); db.reset();
    Require(PhysicalRecords(path) == 0, "manual empty bottom still stores deleted records");
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, {});
    Ok(db->Put({}, "after", "empty")); Ok(db->CompactRange()); Check(*db, {{"after", "empty"}});
    Ok(db->Close());
}
class PausedFilter final : public axiom::CompactionFilter {
public:
    mutable std::mutex mutex; mutable std::condition_variable changed;
    mutable bool entered = false, released = false;
    const char* Name() const override { return "manual.paused-filter.v1"; }
    axiom::Status Filter(const Context&, axiom::Slice key, axiom::Slice, Decision* decision,
                         std::vector<uint8_t>*) const override {
        if (key.ToString() == "hold") {
            std::unique_lock<std::mutex> lock(mutex); entered = true; changed.notify_all();
            changed.wait(lock, [&] { return released; });
        }
        *decision = key.ToString() == "remove" ? Decision::kRemove : Decision::kKeep; return {};
    }
};
void Concurrent(const std::string& path) {
    using namespace std::chrono_literals;
    auto filter = std::make_shared<PausedFilter>(); auto options = Fixture();
    options.compaction_filters.emplace("default", filter);
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    uint64_t quiescent = 0;
    Require(db->GetIntProperty("axiom.compaction-quiescent", &quiescent) && quiescent == 1,
            "empty database did not report quiescence");
    Ok(db->Put({}, "hold", "value")); Ok(db->Put({}, "remove", "value"));
    auto compact = std::async(std::launch::async, [&] { return db->CompactRange(); });
    bool entered;
    { std::unique_lock<std::mutex> lock(filter->mutex); entered = filter->changed.wait_for(lock, 5s, [&] { return filter->entered; }); }
    const bool reports_busy = db->GetIntProperty("axiom.compaction-quiescent", &quiescent) && quiescent == 0;
    auto get = std::async(std::launch::async, [&] { std::vector<uint8_t> value; return db->Get({}, "hold", &value); });
    const bool progress = get.wait_for(2s) == std::future_status::ready;
    auto write = std::async(std::launch::async, [&] {
        auto status = db->Put({}, "hold", "newer");
        return status.ok() ? db->Put({}, "later", "live") : status;
    });
    const bool write_progress = write.wait_for(2s) == std::future_status::ready;
    { std::lock_guard<std::mutex> lock(filter->mutex); filter->released = true; } filter->changed.notify_all();
    Ok(compact.get()); Ok(get.get()); Ok(write.get());
    Require(entered && progress && write_progress, "manual compaction blocked an ordinary read or write");
    Require(reports_busy, "held compaction reported quiescence");
    Check(*db, {{"hold", "newer"}, {"later", "live"}}); Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    Require(PhysicalRecords(path) == 2, "manual filter removal was not physically reclaimed");
}
void FamiliesAndBounds(const std::string& path) {
    const auto options = Fixture(); std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> a, b;
    Ok(db->CreateColumnFamily("a", {}, &a)); Ok(db->CreateColumnFamily("b", {}, &b));
    for (const auto& key : {std::string{}, std::string("b"), std::string("c"), std::string(1, '\xff')}) {
        Ok(db->Put({}, key, "default")); Ok(db->Put({}, *a, key, "a")); Ok(db->Put({}, *b, key, "b"));
    }
    Ok(db->CompactRange(*a, "b", "c"));
    Ok(db->Delete({}, *a, "b")); Ok(db->CompactRange(*a, "b", "c"));
    for (const auto& key : {std::string{}, std::string("b"), std::string("c"), std::string(1, '\xff')}) {
        for (const auto* family : std::array<const axiom::ColumnFamilyHandle*, 3>{
                 &db->DefaultColumnFamily(), a.get(), b.get()}) {
            std::vector<uint8_t> value; const auto status = db->Get({}, *family, key, &value);
            if (family == a.get() && key == "b") Require(status.IsNotFound(), "bounded manual delete resurrected");
            else {
                Ok(status); Require(std::string(value.begin(), value.end()) ==
                    (family == a.get() ? "a" : family == b.get() ? "b" : "default"),
                    "bounded manual compaction crossed family values");
            }
        }
    }
    Require(db->CompactRange(*a, "c", "b").IsInvalidArgument(), "family reversed bounds accepted");
    Ok(db->DropColumnFamily(*a));
    Require(db->CompactRange(*a).IsInvalidArgument(), "dropped family compacted");
    Ok(db->CompactRange(*b)); Ok(db->Close());
    Require(db->CompactRange().code() == axiom::Status::Code::kShutdownInProgress,
            "closed database compacted"); db.reset();
    Ok(axiom::DB::Open(options, path, &db));
    Require(db->CompactRange(*b).IsInvalidArgument(), "handle from previous open compacted");
    Ok(db->Close());
}
void CrashPublication(const std::string& path, bool remove_all, bool committed) {
    const auto options = Fixture(); std::unique_ptr<axiom::DB> db; Model model;
    Ok(axiom::DB::Open(options, path, &db));
    for (size_t i = 0; i < 128; ++i) { model[Key(i)] = std::string(64, static_cast<char>(i)); Ok(db->Put({}, Key(i), model[Key(i)])); }
    Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    const pid_t child = fork(); Require(child >= 0, "cannot fork manual crash fixture");
    if (child == 0) {
        alarm(20);
        try {
            Ok(axiom::DB::Open(options, path, &db));
            if (remove_all) Ok(db->DeleteRange({}, "", std::string(1, '\xff')));
            setenv(committed ? "AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION"
                             : "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION", "1", 1);
            Ok(db->CompactRange());
        } catch (const std::exception& error) { std::cerr << "manual crash child: " << error.what() << '\n'; }
        _exit(90);
    }
    int status = 0; Require(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == (committed ? 88 : 87), "manual publication crash point was not reached");
    if (remove_all) model.clear();
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, model);
    Ok(db->CompactRange()); Check(*db, model); Ok(db->Close()); db.reset();
    Require(PhysicalRecords(path) == model.size(), "crashed manual output did not reclaim exact inputs");
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, model); Ok(db->Close());
}
void AutomaticAfterManual(const std::string& path) {
    const auto options = Fixture(); std::unique_ptr<axiom::DB> db; Model model;
    Ok(axiom::DB::Open(options, path, &db));
    auto put = [&](size_t i) {
        std::string key(4, '\0');
        for (size_t byte = 0; byte < 4; ++byte) key[3 - byte] = static_cast<char>(i >> (byte * 8));
        model[key] = std::string(96, static_cast<char>(i)); Ok(db->Put({}, key, model[key]));
    };
    for (size_t i = 0; i < 128; ++i) put(i);
    Ok(db->CompactRange()); // Leaves a bound physical generation in the bottom.
    for (size_t i = 128; i < 20000; ++i) put(i);
    Ok(db->Flush()); Ok(db->Close()); db.reset(); // Ordinary compactions own this growth.
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, model);
    Ok(db->CompactRange()); Check(*db, model); Ok(db->Close()); db.reset();
    Require(PhysicalRecords(path) == model.size(), "automatic/manual transitions lost physical identity");
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-manual-" + std::to_string(getpid()));
    try { Semantics((root / "semantics").string()); Concurrent((root / "concurrent").string());
        FamiliesAndBounds((root / "families").string());
        for (bool empty : {false, true}) for (bool committed : {false, true})
            CrashPublication((root / (std::string(empty ? "empty-" : "live-") +
                (committed ? "committed" : "pending"))).string(), empty, committed);
        AutomaticAfterManual((root / "automatic").string());
        std::cout << "PASS manual promotion, snapshots, physical GC, empty bottom, families, crash recovery and concurrent reads/writes\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1; }
}
