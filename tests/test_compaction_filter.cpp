#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "bucket_id_allocator.h"
#include "compaction.h"
#include "compaction_filter_registry.h"
#include "flush.h"
#include "physical_run_files.h"
#include "sorted_run_reader.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <thread>
#include <unistd.h>

namespace {
void Require(bool value, const std::string& reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
class TestFilter final : public axiom::CompactionFilter {
public:
    mutable std::atomic<size_t> calls{0};
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    mutable bool entered = false, release = false;
    bool pause = false;
    size_t growth_bytes = 10000;
    const char* Name() const override { return "test.filter.v1"; }
    axiom::Status Filter(const Context&, axiom::Slice key, axiom::Slice, Decision* decision,
                         std::vector<uint8_t>* replacement) const override {
        ++calls;
        const auto text = key.ToString();
        if (pause && text == "hold") {
            std::unique_lock<std::mutex> lock(mutex);
            entered = true; changed.notify_all(); changed.wait(lock, [&] { return release; });
        }
        if (text == "remove") *decision = Decision::kRemove;
        else if (text == "change") { *decision = Decision::kChangeValue; *replacement = {'c'}; }
        else if (text == "grow") { *decision = Decision::kChangeValue; replacement->assign(growth_bytes, 'g'); }
        else if (text == "fail") return axiom::Status::Corruption("test callback refusal");
        else *decision = Decision::kKeep;
        return {};
    }
};
using Rows = std::map<std::string, std::pair<axiom::RecordType, std::string>>;
Rows Read(const std::string& path, const axiom::BucketMetadata& metadata) {
    std::vector<std::string> paths;
    for (auto id : metadata.sstable_ids) paths.push_back(axiom::SstablePath(path, metadata.bucket_id, id, metadata.file_number));
    axiom::SortedRunReader reader;
    Require(reader.Open(paths, path + "/" + metadata.bucket_id + ".vpmeta", false, 0, false), "open filtered output");
    std::vector<uint8_t> key, value; Rows rows;
    while (reader.Next(key, value)) rows.emplace(std::string(key.begin(), key.end()),
        std::make_pair(reader.LastType(), std::string(value.begin(), value.end())));
    Require(!reader.Status(), "filtered output decoding failed"); return rows;
}
axiom::BucketMetadata Compact(const std::string& path, std::string input,
    axiom::BucketIdAllocator& allocator, const axiom::CompactionFilterRegistry* filters,
    uint64_t safe, const axiom::VersionRetention* retention = nullptr) {
    std::error_code error;
    auto result = axiom::CompactRuns(path, {input}, &allocator, 16, 1, 3, true, nullptr, error,
        -1, 0, nullptr, -1, -1, nullptr, 2, nullptr, {}, {}, nullptr, nullptr, 0,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, false, nullptr, false, safe, nullptr, retention, nullptr, filters);
    Require(result && !error, "filter compaction failed: " + error.message()); return std::move(*result);
}
void Physical(const std::string& path) {
    std::filesystem::create_directories(path);
    axiom::BucketIdAllocator allocator(path, 31); std::error_code error;
    Require(allocator.Load(error), "load filter allocator");
    axiom::Memtable table(4u << 20);
    Rows original;
    for (const std::string key : {"change", "fail", "grow", "keep", "remove"}) {
        const std::string value(10000, 'o');
        Require(table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
            reinterpret_cast<const uint8_t*>(value.data()), value.size(), 1) == axiom::Memtable::PutResult::kInserted,
            "filter fixture insert failed");
        original[key] = {axiom::RecordType::kPut, value};
    }
    const auto flush = [&](const std::string& directory, axiom::BucketIdAllocator& ids) {
        const auto id = ids.AllocateBucket(error);
        auto md = axiom::FlushMemtables({&table}, id, directory, 16, 1, 3, nullptr, error,
                                      nullptr, true, 0, axiom::kTypedRecordFormat);
        Require(md && !error && ids.RegisterCompactedRun(ids.ParseBucketId(id), 1, 1, error),
                "filter flush failed");
        return id;
    };
    auto filter = std::make_shared<TestFilter>();
    filter->growth_bytes = 70u << 20; // Cross an SST from a small input value.
    axiom::CompactionFilterRegistry filters({}, false); filters.Install(0, filter);
    {
        const auto pinned_path = path + "/pinned";
        std::filesystem::create_directories(pinned_path);
        axiom::BucketIdAllocator pinned_ids(pinned_path, 31);
        Require(pinned_ids.Load(error), "load pinned filter allocator");
        const axiom::VersionRetention retained({2});
        auto pinned = Compact(pinned_path, flush(pinned_path, pinned_ids), pinned_ids,
                              &filters, UINT64_MAX, &retained);
        Require(filter->calls == 0 && Read(pinned_path, pinned) == original,
                "filter changed a live snapshot value");
    }
    // Start the growth case from the original multi-chunk run. The protected
    // rewrite above coalesces chunks and can leave only one splitter range.
    auto output = Compact(path, flush(path, allocator), allocator, &filters, 0);
    auto expected = original;
    expected["change"].second = "c"; expected["remove"] = {axiom::RecordType::kDelete, ""};
    expected["grow"].second.assign(filter->growth_bytes, 'g');
    Require(Read(path, output) == expected, "non-bottom filter removal failed to retain a tombstone");
    Require(filters.Refusals() == 1 && filters.LastError().IsCorruption(), "filter refusal was not observable");
    Require(output.valid_pages_bitmap.size() <= output.sstable_ids.size() * 2048,
            "sparse file IDs caused dense metadata allocation across holes");
    Require(output.sstable_ids.size() >= 3 && output.sstable_ids.back() > UINT32_MAX,
            "growth fixture did not exercise multiple SSTs and full-width partition IDs");
    axiom::BucketMetadata loaded;
    Require(!loaded.load_from_disk(path, output.bucket_id) && loaded.sstable_ids == output.sstable_ids &&
            Read(path, loaded) == expected, "expanded output failed metadata/reopen round trip");
    output = Compact(path, output.bucket_id, allocator, nullptr, UINT64_MAX);
    expected.erase("remove"); Require(Read(path, output) == expected, "bottom failed to reclaim filter tombstone");
}
axiom::Options Fixture(const std::shared_ptr<const axiom::CompactionFilter>& filter) {
    // Existing correctness fixture, separate from representative settings.
    axiom::Options o; o.disable_wal = !axiom::test::feature_wal_enabled; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    if (filter) o.compaction_filters.emplace("default", filter);
    return o;
}
void Publication(const std::string& path) {
    using namespace std::chrono_literals;
    auto filter = std::make_shared<TestFilter>(); filter->pause = true;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(filter), path, &db));
    Ok(db->Put({}, "hold", "value")); Ok(db->Put({}, "remove", "value")); Ok(db->Flush());
    auto writer = std::async(std::launch::async, [&] {
        for (size_t i = 0; i < 8; ++i) { Ok(db->Put({}, "filler" + std::to_string(i), "value")); Ok(db->Flush()); }
    });
    bool entered;
    {
        std::unique_lock<std::mutex> lock(filter->mutex);
        entered = filter->changed.wait_for(lock, 5s, [&] { return filter->entered; });
    }
    auto snapshot = std::async(std::launch::async, [&] { return db->GetSnapshot(); });
    auto point = std::async(std::launch::async, [&] { std::vector<uint8_t> value; return db->Get({}, "hold", &value); });
    const bool point_progress = point.wait_for(5s) == std::future_status::ready;
    const bool snapshot_waits = snapshot.wait_for(20ms) != std::future_status::ready;
    {
        std::lock_guard<std::mutex> lock(filter->mutex); filter->release = true;
    }
    filter->changed.notify_all();
    writer.get(); Ok(point.get()); auto pinned = snapshot.get();
    Require(entered && point_progress && snapshot_waits && pinned, "filter publication fence blocked points or admitted an unstable snapshot");
    const size_t calls = filter->calls.load();
    for (size_t i = 0; i < 8; ++i) { Ok(db->Put({}, "later" + std::to_string(i), "value")); Ok(db->Flush()); }
    Require(filter->calls.load() == calls, "filter ran while a snapshot was live");
    pinned = {}; Ok(db->Close()); db.reset();
    Require(axiom::DB::Open(Fixture(nullptr), path, &db).IsInvalidArgument() && !db, "reopen forgot filter identity");
    Ok(axiom::DB::Open(Fixture(filter), path, &db)); Ok(db->Close());
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-filter-" + std::to_string(getpid()));
    try { Physical((root / "physical").string()); Publication((root / "publication").string());
        std::cout << "PASS filter values, propagated/reclaimed tombstones, refusals, snapshots and reopen\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1; }
}
