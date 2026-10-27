#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "bucket_id_allocator.h"
#include "bucket_metadata.h"
#include "ttl_value.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <map>
#include <unistd.h>

namespace {
void Require(bool ok, const std::string& text) { if (!ok) throw std::runtime_error(text); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
class TestClock final : public axiom::Clock {
public:
    std::atomic<uint64_t> now{100000000};
    uint64_t NowMicros() const noexcept override { return now.load(); }
    void Seconds(uint64_t value) { now.store(value * 1000000); }
};
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "ttl.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer,
                              std::vector<uint8_t>* output) const override {
        output->assign(older.data(), older.data() + older.size());
        output->insert(output->end(), newer.data(), newer.data() + newer.size()); return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                           std::vector<uint8_t>* output) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, output);
    }
};
class Change final : public axiom::CompactionFilter {
public:
    const char* Name() const override { return "ttl.change.v1"; }
    axiom::Status Filter(const Context&, axiom::Slice key, axiom::Slice value, Decision* decision,
                         std::vector<uint8_t>* output) const override {
        if (key.ToString() != "change") { *decision = Decision::kKeep; return {}; }
        Require(value.ToString() == "before" || value.ToString() == "after", "user filter saw TTL envelope");
        output->assign({'a','f','t','e','r'}); *decision = Decision::kChangeValue; return {};
    }
};
axiom::Options Fixture(const std::shared_ptr<TestClock>& clock) {
    axiom::Options options; options.disable_wal = !axiom::test::feature_wal_enabled; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false; options.memtable_bytes = 256u << 10;
    options.flush_threads = 2; options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12; options.clock = clock; options.ttl_seconds["default"] = 10;
    return options;
}
void Get(axiom::DB& db, axiom::Slice key, const std::string* expected, const axiom::ReadOptions& read = {}) {
    std::vector<uint8_t> value; const auto status = db.Get(read, key, &value);
    if (!expected) { Require(status.IsNotFound() && value.empty(), "expired key remained visible"); return; }
    Ok(status); Require(std::string(value.begin(), value.end()) == *expected, "TTL value mismatch");
}
void Value(axiom::DB& db, axiom::Slice key, const std::string& expected, const axiom::ReadOptions& read = {}) {
    Get(db, key, &expected, read);
}
using Model = std::map<std::string, std::string>;
void Iterate(axiom::Iterator& iterator, const Model& model) {
    iterator.SeekToFirst();
    for (const auto& [key, value] : model) {
        Require(iterator.Valid() && iterator.key().ToString() == key && iterator.value().ToString() == value,
                "TTL forward iterator mismatch: " + iterator.status().ToString()); iterator.Next();
    }
    Require(!iterator.Valid(), "TTL forward iterator retained expired key"); Ok(iterator.status());
    iterator.SeekToLast();
    for (auto at = model.rbegin(); at != model.rend(); ++at) {
        Require(iterator.Valid() && iterator.key().ToString() == at->first && iterator.value().ToString() == at->second,
                "TTL reverse iterator mismatch: " + iterator.status().ToString()); iterator.Prev();
    }
    Require(!iterator.Valid(), "TTL reverse iterator retained expired key"); Ok(iterator.status());
}
void Codec() {
    axiom::TtlMergeOperator op(std::make_shared<Append>());
    // Every parenthesization of three operands must retain the same expiry
    // gaps, including a clock moving backwards. Payload composition is ordered.
    for (uint64_t a : {0u, 5u, 15u}) for (uint64_t b : {0u, 5u, 15u}) for (uint64_t c : {0u, 5u, 15u}) {
        std::vector<uint8_t> x, y, z, xy, yz, left, right;
        Ok(axiom::TtlValue::Write("a", a * 1000000, 10, &x));
        Ok(axiom::TtlValue::Write("b", b * 1000000, 10, &y));
        Ok(axiom::TtlValue::Write("c", c * 1000000, 10, &z));
        const auto slice = [](const auto& bytes) { return axiom::Slice(bytes.data(), bytes.size()); };
        Ok(op.PartialMerge("key", slice(x), slice(y), &xy)); Ok(op.PartialMerge("key", slice(y), slice(z), &yz));
        Ok(op.PartialMerge("key", slice(xy), slice(z), &left)); Ok(op.PartialMerge("key", slice(x), slice(yz), &right));
        Require(left == right, "TTL operand composition is not associative");
        axiom::TtlValue decoded; Ok(axiom::TtlValue::Decode(slice(left), &decoded));
        std::string expected = "a";
        if (b >= a + 10) expected.clear();
        expected += "b";
        if (c >= b + 10) expected.clear();
        expected += "c";
        Require(decoded.payload.ToString() == expected, "TTL composition crossed an expiry gap");
    }
    std::vector<uint8_t> bytes;
    Require(axiom::TtlValue::Write("x", UINT64_MAX - 1, 1, &bytes).IsInvalidArgument(), "TTL clock wrapped");
    axiom::TtlValue decoded;
    Require(axiom::TtlValue::Decode("raw", &decoded).IsCorruption(), "raw value accepted as TTL envelope");
}
void Visibility(const std::string& path) {
    auto clock = std::make_shared<TestClock>(); auto options = Fixture(clock);
    options.compaction_filters["default"] = std::make_shared<Change>();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    Ok(db->Put({}, "", "")); Ok(db->Put({}, "a", "old")); Ok(db->Put({}, "change", "before"));
    clock->Seconds(105); axiom::WriteBatch batch;
    Ok(batch.Put("b", "live")); Ok(batch.Put("shadow", "first")); Ok(batch.Put("shadow", "latest"));
    Ok(db->Write({}, batch));
    axiom::ReadOptions pinned{db->GetSnapshot()}; auto iterator = db->NewIterator();
    const Model old{{"", ""}, {"a", "old"}, {"b", "live"}, {"change", "before"}, {"shadow", "latest"}};
    clock->Seconds(110); Get(*db, "a", nullptr); Value(*db, "b", "live"); Value(*db, "a", "old", pinned);
    Iterate(*iterator, old); // Iterator captures time even without an explicit snapshot.
    auto latest = db->NewIterator(); Iterate(*latest, {{"b", "live"}, {"shadow", "latest"}}); latest.reset();
    std::array<axiom::Slice, 3> keys{"a", "b", "shadow"};
    std::array<std::vector<uint8_t>, 3> values; std::array<axiom::Status, 3> statuses;
    Ok(db->MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].IsNotFound() && statuses[1].ok() && statuses[2].ok(), "TTL MultiGet visibility disagrees");
    Ok(db->CompactRange()); Value(*db, "a", "old", pinned); Iterate(*iterator, old);
    clock->Seconds(115); Get(*db, "b", nullptr); Get(*db, "shadow", nullptr);
    pinned = {}; iterator.reset(); Ok(db->CompactRange());
    clock->Seconds(120); Ok(db->Put({}, "change", "before")); Ok(db->CompactRange());
    Value(*db, "change", "after"); clock->Seconds(130); Get(*db, "change", nullptr);
    Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    axiom::BucketIdAllocator ids(path, 65535); std::error_code error; Require(ids.Load(error), "TTL GC metadata load failed");
    for (const auto& id : ids.GetRecencyOrder()) {
        axiom::BucketMetadata md; Require(!md.load_from_disk(path, id) && md.data_pages() == 0 && !md.range_tombstones,
            "expired values were not physically reclaimed at bottom");
    }
    options.ttl_seconds.clear(); // Persisted TTL is sufficient to reopen.
    Ok(axiom::DB::Open(options, path, &db)); Get(*db, "a", nullptr); Ok(db->Close()); db.reset();
    options.ttl_seconds["default"] = 20;
    Require(axiom::DB::Open(options, path, &db).IsInvalidArgument(), "persisted TTL changed on reopen");
}
void MergesAndTransactions(const std::string& path) {
    auto clock = std::make_shared<TestClock>(); auto options = Fixture(clock);
    options.merge_operators["default"] = std::make_shared<Append>();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    Ok(db->Put({}, "key", "base")); clock->Seconds(101); Ok(db->Merge({}, "key", "a"));
    Value(*db, "key", "basea"); Ok(db->CompactRange());
    clock->Seconds(112); Ok(db->Merge({}, "key", "b")); clock->Seconds(115); Ok(db->Merge({}, "key", "c"));
    Value(*db, "key", "bc"); axiom::ReadOptions pinned{db->GetSnapshot()};
    Ok(db->CompactRange()); clock->Seconds(127); Get(*db, "key", nullptr); Value(*db, "key", "bc", pinned);
    Ok(db->Merge({}, "key", "d")); Value(*db, "key", "d"); Value(*db, "key", "bc", pinned);
    pinned = {}; Ok(db->CompactRange());
    clock->Seconds(128); std::unique_ptr<axiom::Transaction> transaction;
    Ok(db->BeginTransaction({}, {}, &transaction)); Ok(transaction->Merge("key", "e"));
    Ok(transaction->Put("private", "own")); Ok(transaction->SetSavePoint());
    Ok(transaction->Put("private", "discard")); Ok(transaction->RollbackToSavePoint());
    std::vector<uint8_t> value; Ok(transaction->Get("key", &value));
    Require(std::string(value.begin(), value.end()) == "de", "TTL private merge lost snapshot base");
    auto iterator = transaction->NewIterator(); Iterate(*iterator, {{"key", "de"}, {"private", "own"}});
    clock->Seconds(150); Ok(transaction->Get("key", &value));
    Require(std::string(value.begin(), value.end()) == "de", "transaction read time advanced");
    Ok(transaction->Commit()); Value(*db, "key", "e"); Value(*db, "private", "own");
    Iterate(*iterator, {{"key", "de"}, {"private", "own"}}); iterator.reset(); transaction.reset();
    Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    options.ttl_seconds.clear(); Ok(axiom::DB::Open(options, path, &db)); Value(*db, "key", "e");
    clock->Seconds(160); Get(*db, "key", nullptr); Get(*db, "private", nullptr); Ok(db->CompactRange()); Ok(db->Close());
}
void Families(const std::string& path) {
    auto clock = std::make_shared<TestClock>(); auto options = Fixture(clock); options.ttl_seconds.clear();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    axiom::ColumnFamilyOptions family_options; family_options.ttl_seconds = 3;
    std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(db->CreateColumnFamily("short", family_options, &family));
    axiom::WriteBatch batch; Ok(batch.Put("key", "durable")); Ok(batch.Put(*family, "key", "short"));
    Ok(db->Write({}, batch)); clock->Seconds(103);
    Value(*db, "key", "durable"); std::vector<uint8_t> value;
    Require(db->Get({}, *family, "key", &value).IsNotFound(), "family TTL did not expire");
    Ok(db->CompactRange(*family)); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, path, &db)); Ok(db->GetColumnFamily("short", &family));
    Require(db->Get({}, *family, "key", &value).IsNotFound(), "family TTL was lost on reopen");
    Value(*db, "key", "durable"); Ok(db->Close()); db.reset();
    options.ttl_seconds["default"] = 3;
    Require(axiom::DB::Open(options, path, &db).IsInvalidArgument(), "TTL enabled over existing raw values");
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto path = std::filesystem::temp_directory_path() / ("axiom-ttl-" + std::to_string(getpid()));
    try { Codec(); Visibility((path / "visibility").string()); MergesAndTransactions((path / "merge").string());
        Families((path / "families").string());
        std::cout << "PASS TTL time boundaries, snapshots, iterators, transactions, merge gaps, filters, reclamation and reopen\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << path << '\n'; return 1; }
}
