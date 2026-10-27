#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {
void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
class Append final : public axiom::MergeOperator {
public:
    explicit Append(std::string name = "test.append.v1") : name_(std::move(name)) {}
    mutable std::atomic<size_t> partial{0}, full{0};
    const char* Name() const override { return name_.c_str(); }
    axiom::Status PartialMerge(axiom::Slice key, axiom::Slice older, axiom::Slice newer,
                               std::vector<uint8_t>* out) const override {
        ++partial;
        if (key.ToString() == "reject") return axiom::Status::Corruption("rejected by operator");
        if (key.ToString() == "throw") throw std::runtime_error("operator exception");
        if (!older.empty()) out->insert(out->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) out->insert(out->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                            std::vector<uint8_t>* out) const override {
        ++full; return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
    }
private:
    std::string name_;
};
axiom::Options Fixture(const std::shared_ptr<const axiom::MergeOperator>& operation) {
    // Existing bounded column-family correctness fixture; never a benchmark profile.
    axiom::Options o; o.disable_wal = !axiom::test::feature_wal_enabled; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    if (operation) o.merge_operators.emplace("default", operation);
    return o;
}
using Model = std::map<std::string, std::string>;
void Check(axiom::DB& db, const axiom::ReadOptions& options, const Model& model) {
    std::vector<axiom::Slice> keys;
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; uint64_t seq;
        Ok(db.GetWithSeq(options, key, &value, &seq));
        Require(std::string(value.begin(), value.end()) == expected && seq != UINT64_MAX,
                "merged Get mismatch key=" + key + " expected_bytes=" + std::to_string(expected.size()) +
                " got_bytes=" + std::to_string(value.size()));
        keys.emplace_back(key);
    }
    std::vector<std::vector<uint8_t>> values(keys.size()); std::vector<axiom::Status> statuses(keys.size());
    Ok(db.MultiGet(options, keys.data(), keys.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < keys.size(); ++i) {
        Ok(statuses[i]); Require(std::string(values[i].begin(), values[i].end()) == model.at(keys[i].ToString()),
                                "merged MultiGet mismatch");
    }
    auto cursor = db.NewIterator(options); cursor->SeekToFirst();
    for (const auto& [key, value] : model) {
        Require(cursor->Valid() && cursor->key().ToString() == key && cursor->value().ToString() == value,
                "forward merged iterator mismatch key=" + key + " status=" + cursor->status().ToString());
        cursor->Next();
    }
    Require(!cursor->Valid() && cursor->status().ok(), "forward merge leaked a hidden key");
    cursor->SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        Require(cursor->Valid() && cursor->key().ToString() == it->first && cursor->value().ToString() == it->second,
                "reverse merged iterator mismatch key=" + it->first + " status=" + cursor->status().ToString());
        cursor->Prev();
    }
    Require(!cursor->Valid() && cursor->status().ok(), "reverse merge leaked a hidden key");
}
void ModelAndReopen(const std::string& path) {
    auto append = std::make_shared<Append>(); auto options = Fixture(append);
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    Ok(db->Put({}, "k", "base")); Ok(db->Merge({}, "k", "A")); Ok(db->Merge({}, "k", "B"));
    Require(append->full.load() == 0 && append->partial.load() == 0, "Merge eagerly read/resolved its base");
    Model model{{"k", "baseAB"}}; Check(*db, {}, model);
    const std::vector<std::string> keys{"", "a", "b", "c", std::string("binary\0key", 10), "z"};
    for (const auto& key : keys) { Ok(db->Merge({}, key, "")); model[key] = ""; }
    for (unsigned round = 0; round < 8; ++round) {
        for (const auto& key : keys) {
            const std::string operand(513 + round * 137, static_cast<char>('a' + round));
            Ok(db->Merge({}, key, operand)); model[key] += operand;
        }
        Ok(db->Flush());
    }
    axiom::ReadOptions old; old.snapshot = db->GetSnapshot(); const Model before = model;
    Ok(db->Delete({}, "a")); Ok(db->Merge({}, "a", "after-delete")); model["a"] = "after-delete";
    Ok(db->DeleteRange({}, "b", "d"));
    for (auto it = model.lower_bound("b"); it != model.end() && it->first < "d";) it = model.erase(it);
    Ok(db->Merge({}, "c", "after-range")); model["c"] = "after-range";
    axiom::WriteBatch batch;
    Ok(batch.Merge("k", "ignored")); Ok(batch.Put("k", "replacement"));
    Ok(batch.Merge("k", "1")); Ok(batch.Merge("k", "2")); Ok(db->Write({}, batch)); model["k"] = "replacement12";
    Ok(db->Flush()); Check(*db, {}, model); Check(*db, old, before);
    std::vector<uint8_t> value; uint64_t seq;
    Require(db->GetWithSeq({}, "b", &value, &seq).IsNotFound() && seq != UINT64_MAX,
            "range-deleted merge lost deletion sequence");
    old.snapshot = {}; Ok(db->Close()); db.reset();
    auto missing = Fixture(nullptr);
    Require(axiom::DB::Open(missing, path, &db).IsInvalidArgument() && !db,
            "reopen accepted missing persisted operator");
    const auto wrong = Fixture(std::make_shared<Append>("test.different.v1"));
    Require(axiom::DB::Open(wrong, path, &db).IsInvalidArgument() && !db,
            "reopen accepted a different operator identity");
    Ok(axiom::DB::Open(options, path, &db)); Check(*db, {}, model);
    std::unique_ptr<axiom::ColumnFamilyHandle> family;
    axiom::ColumnFamilyOptions family_options; family_options.merge_operator = append;
    Ok(db->CreateColumnFamily("other", family_options, &family));
    Ok(db->Merge({}, *family, "k", "other-value")); Ok(db->Get({}, *family, "k", &value));
    Require(std::string(value.begin(), value.end()) == "other-value", "family merge used default base");
    Ok(db->Flush()); Ok(db->Close()); db.reset();
    Require(axiom::DB::Open(options, path, &db).IsInvalidArgument(), "reopen omitted other-family operator");
    options.merge_operators.emplace("other", append);
    Ok(axiom::DB::Open(options, path, &db)); Ok(db->GetColumnFamily("other", &family));
    Ok(db->Get({}, *family, "k", &value)); Require(std::string(value.begin(), value.end()) == "other-value", "family operand lost on reopen");
    Check(*db, {}, model); Ok(db->Close());
}
void FailuresAndConcurrency(const std::string& path) {
    auto append = std::make_shared<Append>(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(append), path, &db));
    for (const auto& key : {"reject", "throw"}) {
        Ok(db->Merge({}, key, "operand")); std::vector<uint8_t> value{99};
        const auto status = db->Get({}, key, &value);
        Require((std::string(key) == "reject" ? status.IsCorruption() : status.IsIOError()) && value.empty(),
                "operator callback error escaped or returned an operand as value");
        auto iterator = db->NewIterator(); iterator->Seek(key);
        Require(!iterator->Valid() && !iterator->status().ok(), "iterator ignored merge failure");
        Ok(db->Delete({}, key));
    }
    Ok(db->Put({}, "counter", "")); std::atomic<bool> done{false}, bad{false};
    std::thread reader([&] {
        while (!done.load()) {
            std::vector<uint8_t> value;
            if (!db->Get({}, "counter", &value).ok() || value.size() > 256 ||
                std::any_of(value.begin(), value.end(), [](uint8_t c) { return c != 'x'; })) bad = true;
        }
    });
    for (size_t i = 0; i < 256; ++i) {
        const auto status = db->Merge({}, "counter", "x"); if (!status.ok()) bad = true;
        if (i % 16 == 15 && !db->Flush().ok()) bad = true;
    }
    done = true; reader.join(); Require(!bad.load(), "concurrent merge/flush/read failed");
    std::vector<uint8_t> value; Ok(db->Get({}, "counter", &value));
    Require(value == std::vector<uint8_t>(256, 'x'), "concurrent compaction truncated operand chain");
    Ok(db->Close());
}
void Transactions(const std::string& path) {
    auto append = std::make_shared<Append>(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(append), path, &db));
    for (const auto mode : {axiom::TransactionOptions::Mode::kOptimistic,
                            axiom::TransactionOptions::Mode::kPessimistic}) {
        Ok(db->Put({}, "k", "base"));
        axiom::TransactionOptions options; options.mode = mode;
        std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction({}, options, &tx));
        Ok(tx->Merge("k", "1")); Ok(tx->Merge("k", "2"));
        std::vector<uint8_t> value; Ok(tx->Get("k", &value));
        Require(std::string(value.begin(), value.end()) == "base12", "transaction operands read in wrong order");
        Ok(db->Get({}, "k", &value)); Require(std::string(value.begin(), value.end()) == "base", "private merge leaked");
        Ok(tx->SetSavePoint()); Ok(tx->Merge("k", "discard")); Ok(tx->RollbackToSavePoint());
        auto iterator = tx->NewIterator(); iterator->Seek("k");
        Require(iterator->Valid() && iterator->value().ToString() == "base12", "pending merge iterator failed");
        Ok(tx->Merge("k", "3")); Require(iterator->value().ToString() == "base12", "iterator private view changed");
        if (mode == axiom::TransactionOptions::Mode::kPessimistic) {
            axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
            Require(db->Merge(no_wait, "k", "outside").IsBusy(), "public merge bypassed transaction lock");
        }
        Ok(tx->Commit()); Ok(db->Get({}, "k", &value));
        Require(std::string(value.begin(), value.end()) == "base123", "committed transaction operands lost");
        iterator->SeekToLast(); Require(iterator->Valid() && iterator->value().ToString() == "base12",
            "commit invalidated captured pending merge iterator");
        iterator.reset();
        Ok(db->BeginTransaction({}, options, &tx));
        Ok(tx->Delete("k")); Ok(tx->Merge("k", "new")); Ok(tx->Merge("k", "-tail"));
        Ok(tx->Get("k", &value)); Require(std::string(value.begin(), value.end()) == "new-tail", "private delete resurrected old base");
        Ok(tx->Commit());
        Ok(db->BeginTransaction({}, options, &tx)); Ok(tx->Put("k", "replacement")); Ok(tx->Merge("k", "!"));
        Ok(tx->Commit()); Ok(db->Get({}, "k", &value));
        Require(std::string(value.begin(), value.end()) == "replacement!", "private Put/Merge order failed");
    }
    std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction({}, {}, &tx));
    Ok(tx->Merge("k", "conflict")); Ok(db->Merge({}, "k", "concurrent"));
    Require(tx->Commit().IsBusy(), "external merge did not conflict with snapshot transaction"); Ok(tx->Rollback());
    Ok(db->BeginTransaction({}, {}, &tx)); Ok(tx->Merge("reject", "invalid"));
    std::vector<uint8_t> value; Require(tx->Get("reject", &value).IsCorruption(), "private callback failure ignored");
    auto iterator = tx->NewIterator(); Require(!iterator->status().ok(), "private iterator ignored callback failure");
    axiom::ReadOptions bounded; bounded.iterate_upper_bound = "q";
    auto unaffected = tx->NewIterator(bounded); unaffected->SeekToFirst();
    Require(unaffected->Valid() && unaffected->key().ToString() == "k" && unaffected->status().ok(),
            "out-of-bounds pending merge poisoned a bounded iterator");
    unaffected.reset();
    Ok(tx->Commit()); // Validation uses sequence identity without invoking FullMerge.
    Ok(db->BeginTransaction({}, {}, &tx)); Ok(tx->Delete("reject")); Ok(tx->Commit());
    Require(db->Get({}, "reject", &value).IsNotFound(), "invalid merge value could not be deleted transactionally");
    Ok(db->Close());
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-merge-" + std::to_string(getpid()));
    try {
        ModelAndReopen((root / "model").string()); FailuresAndConcurrency((root / "concurrent").string());
        Transactions((root / "transactions").string());
        std::cout << "PASS deferred merge reads, batches, snapshots, deletion, families, reopen and concurrency\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1; }
}
