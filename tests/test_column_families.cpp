#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "column_family_registry.h"
#include "database.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>
#include <unistd.h>

namespace {
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Options() {
    axiom::Options options;
    options.disable_wal = !axiom::test::feature_wal_enabled;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10;
    options.flush_threads = 2;
    options.compaction_threads = 2;
    options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
void Check(axiom::DB& db, const axiom::ColumnFamilyHandle& family, const Model& model) {
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value;
        Ok(db.Get({}, family, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "family value contamination");
    }
    auto iterator = db.NewIterator({}, family);
    iterator->SeekToFirst();
    for (const auto& [key, value] : model) {
        Require(iterator->Valid() && iterator->key().ToString() == key && iterator->value().ToString() == value,
                "forward family iterator contamination " + iterator->status().ToString());
        iterator->Next();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "family iterator exceeded upper bound");
    iterator->SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        Require(iterator->Valid() && iterator->key().ToString() == it->first && iterator->value().ToString() == it->second,
                "reverse family iterator contamination " + iterator->status().ToString());
        iterator->Prev();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "family iterator exceeded lower bound");
}
void Prefixes() {
    for (uint32_t id : {0u, 1u, 126u, 127u, 128u, 129u, 16383u, 16384u, UINT32_MAX}) {
        const auto prefix = axiom::ColumnFamilyRegistry::Prefix(id);
        const auto limit = axiom::ColumnFamilyRegistry::Limit(id);
        uint32_t decoded = 0; size_t length = 0;
        Ok(axiom::ColumnFamilyRegistry::DecodePrefix(prefix, &decoded, &length));
        Require(decoded == id && length == prefix.size(), "family prefix round trip failed");
        Require(axiom::Slice(prefix + std::string(100, '\xff')).compare(limit) < 0, "family range lost binary suffix");
        for (uint32_t other : {0u, 1u, 127u, 128u, 16383u, 16384u, UINT32_MAX}) {
            const auto key = axiom::ColumnFamilyRegistry::Prefix(other) + "key";
            Require((axiom::Slice(key).compare(prefix) >= 0 && axiom::Slice(key).compare(limit) < 0) == (id == other),
                    "family prefix intervals overlap");
        }
    }
}
void ModelAndReopen(const std::string& path) {
    auto options = Options();
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, path, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> a, b;
    Ok(db->CreateColumnFamily("alpha", {}, &a));
    Ok(db->CreateColumnFamily("beta", {}, &b));
    Model ma, mb, base;
    for (const auto& key : std::vector<std::string>{"", std::string("a\0z", 3), "b", "c", "same", std::string(5000, 'z')}) {
        ma[key] = "a" + key; mb[key] = "b" + key; base[key] = "default" + key;
        Ok(db->Put({}, *a, key, ma[key])); Ok(db->Put({}, *b, key, mb[key])); Ok(db->Put({}, key, base[key]));
    }
    Check(*db, *a, ma); Check(*db, *b, mb); Check(*db, db->DefaultColumnFamily(), base);
    axiom::ReadOptions old{db->GetSnapshot()};
    auto retained = db->NewIterator(old, *a);
    retained->Seek("same");
    axiom::WriteBatch batch;
    Ok(batch.Put(*a, "same", "updated-a")); Ok(batch.Put(*b, "same", "updated-b"));
    Ok(batch.DeleteRange(*a, "b", "d"));
    Ok(db->Write({}, batch));
    ma["same"] = "updated-a"; ma.erase("b"); ma.erase("c"); mb["same"] = "updated-b";
    Ok(db->Flush());
    Check(*db, *a, ma); Check(*db, *b, mb);
    std::array<axiom::Slice, 3> keys{"same", "same", "same"};
    std::array<const axiom::ColumnFamilyHandle*, 3> families{a.get(), b.get(), &db->DefaultColumnFamily()};
    std::array<std::vector<uint8_t>, 3> values;
    std::array<axiom::Status, 3> statuses;
    Ok(db->MultiGet({}, families.data(), keys.data(), keys.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < 3; ++i) Ok(statuses[i]);
    Require(std::string(values[0].begin(), values[0].end()) == "updated-a" &&
            std::string(values[1].begin(), values[1].end()) == "updated-b" &&
            std::string(values[2].begin(), values[2].end()) == "defaultsame", "cross-family MultiGet mismatch");
    axiom::ReadOptions bounded;
    bounded.iterate_lower_bound = "b"; bounded.iterate_upper_bound = "same";
    auto iterator = db->NewIterator(bounded, *b);
    iterator->SeekToLast();
    Require(iterator->Valid() && iterator->key().ToString() == "c", "family reverse upper bound failed");
    iterator->Prev(); Require(iterator->Valid() && iterator->key().ToString() == "b", "family lower bound failed");
    iterator->Prev(); Require(!iterator->Valid() && iterator->status().ok(), "family bound escaped");
    axiom::WriteBatch invalid;
    Ok(invalid.Put("must-not-exist", "value")); Ok(invalid.Put("bad", "value", 999));
    Require(db->Write({}, invalid).IsInvalidArgument(), "unknown family id accepted");
    Require(db->Get({}, "must-not-exist", &values[0]).IsNotFound(), "invalid family batch partly published");
    Require(db->DropColumnFamily(db->DefaultColumnFamily()).IsInvalidArgument(), "default family dropped");
    const uint32_t old_id = a->id(), beta_id = b->id();
    Ok(db->DropColumnFamily(*a));
    Require(db->Put({}, *a, "new", "bad").IsInvalidArgument(), "dropped handle wrote data");
    retained->Seek("same");
    Require(retained->Valid() && retained->value().ToString() == "asame", "drop invalidated an existing snapshot iterator");
    std::unique_ptr<axiom::ColumnFamilyHandle> recreated;
    Ok(db->CreateColumnFamily("alpha", {}, &recreated));
    Require(recreated->id() > old_id && recreated->id() != b->id(), "dropped family id was reused");
    Check(*db, *recreated, {});
    Ok(db->Put({}, *recreated, "same", "recreated"));
    Ok(db->Close());
    retained.reset(); iterator.reset(); old = {};
    db.reset();
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, path, &db));
    Require(db->Put({}, *b, "foreign", "bad").IsInvalidArgument(), "handle from previous open was accepted");
    Ok(db->GetColumnFamily("beta", &b));
    Require(b->id() == beta_id, "family id changed on reopen");
    Ok(db->GetColumnFamily("alpha", &recreated));
    Check(*db, *b, mb); Check(*db, db->DefaultColumnFamily(), base);
    Check(*db, *recreated, {{"same", "recreated"}});
    std::vector<axiom::ColumnFamilyDescriptor> listed;
    Ok(db->ListColumnFamilies(&listed)); Require(listed.size() == 3, "dropped family was listed");
    // A valid drop intent is durable before its tombstone. Reopen must finish
    // that exact state before exposing the database to callers.
    const auto pending_id = recreated->id();
    Ok(db->Close()); db.reset();
    axiom::ColumnFamilyRegistry registry(path);
    Ok(registry.Open(false, false));
    registry.Find(pending_id)->state = axiom::ColumnFamilyRegistry::State::kDropPending;
    Ok(registry.Persist());
    Ok(axiom::DB::Open(options, path, &db));
    Require(db->GetColumnFamily("alpha", &recreated).IsNotFound(), "pending drop reopened as live");
    Ok(db->CreateColumnFamily("alpha", {}, &recreated)); Check(*db, *recreated, {});
    Ok(db->Close()); db.reset();
    Ok(registry.Open(false, false));
    Require(registry.Find(pending_id)->state == axiom::ColumnFamilyRegistry::State::kDropped, "drop intent not completed durably");
    bool plain_rejected = false;
    try { axiom::DatabaseConfig config; config.data_directory = path; axiom::Database wrong(config); }
    catch (const std::system_error& error) { plain_rejected = error.code() == std::errc::invalid_argument; }
    Require(plain_rejected, "plain interface reinterpreted prefixed keys");
    std::fstream file(path + "/CFREGISTRY", std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(9); file.put('\xff'); file.close();
    Require(axiom::DB::Open(options, path, &db).IsCorruption(), "corrupt family registry accepted");
}
void ConditionalCatalog(const std::string& path) {
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Options(), path, &db));
    uint64_t next = 0;
    Require(db->GetIntProperty("axiom.next-column-family-id", &next) && next == 1, "initial catalog identity");
    std::unique_ptr<axiom::ColumnFamilyHandle> first, replay, second;
    Require(db->EnsureColumnFamily("conditional", {}, 2, &first).code() == axiom::Status::Code::kAborted, "conditional create skipped an identity");
    Require(db->EnsureColumnFamily("conditional", {}, 0, &first).IsInvalidArgument(), "conditional create accepted default id");
    Ok(db->EnsureColumnFamily("conditional", {}, 1, &first));
    Ok(db->Put({}, *first, "key", "original"));
    Ok(db->CreateColumnFamily("other", {}, &second));
    Ok(db->EnsureColumnFamily("conditional", {}, 1, &replay));
    Require(replay->id() == first->id(), "creation replay changed identity");
    Check(*db, *replay, {{"key", "original"}});
    axiom::ColumnFamilyOptions different; different.ttl_seconds = 1;
    Require(db->EnsureColumnFamily("conditional", different, 1, &replay).IsInvalidArgument(), "creation replay changed options");
    Require(db->EnsureColumnFamilyDropped("other", 1).code() == axiom::Status::Code::kAborted, "conditional drop ignored name/id pairing");
    Require(db->EnsureColumnFamilyDropped("default", 0).IsInvalidArgument(), "conditional drop accepted default");
    Ok(db->EnsureColumnFamilyDropped("conditional", 1));
    Ok(db->CreateColumnFamily("conditional", {}, &second));
    const auto replacement_id = second->id();
    Require(replacement_id > 1, "conditional drop recycled an identity");
    Ok(db->Put({}, *second, "key", "replacement"));
    Ok(db->EnsureColumnFamilyDropped("conditional", 1));
    Check(*db, *second, {{"key", "replacement"}});
    Require(db->EnsureColumnFamily("conditional", {}, 1, &replay).code() == axiom::Status::Code::kAborted, "creation replay adopted replacement");
    Require(db->EnsureColumnFamilyDropped("conditional", UINT32_MAX).code() == axiom::Status::Code::kAborted, "drop invented historical identity");
    Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->EnsureColumnFamilyDropped("conditional", 1));
    Ok(db->GetColumnFamily("conditional", &second));
    Require(second->id() == replacement_id, "restart changed replacement identity");
    Check(*db, *second, {{"key", "replacement"}});
    Require(db->GetIntProperty("axiom.next-column-family-id", &next) && next == uint64_t{replacement_id} + 1,
            "conditional replay allocated an identity");
    Ok(db->Close());
}

void AtomicFamilies(const std::string& path) {
    std::unique_ptr<axiom::DB> db, other;
    Ok(axiom::DB::Open(Options(), path, &db));
    Ok(axiom::DB::Open(Options(), path + "-other", &other));
    std::unique_ptr<axiom::ColumnFamilyHandle> a, b, foreign;
    Ok(db->CreateColumnFamily("a", {}, &a)); Ok(db->CreateColumnFamily("b", {}, &b));
    Ok(other->CreateColumnFamily("a", {}, &foreign));
    axiom::WriteBatch ownership;
    Ok(ownership.Put(*a, "key", "value"));
    Require(ownership.Put(*foreign, "key", "value").IsInvalidArgument(), "mixed database handles entered a batch");
    Require(other->Write({}, ownership).IsInvalidArgument(), "foreign bound batch was accepted");
    // Ownership is decided by owner identity: a live foreign handle is
    // rejected by direct and transactional operations, an owned one is not.
    Require(db->Put({}, *foreign, "key", "value").IsInvalidArgument(), "live foreign handle wrote data");
    std::vector<uint8_t> read;
    Require(db->Get({}, *foreign, "key", &read).IsInvalidArgument(), "live foreign handle read data");
    {
        std::unique_ptr<axiom::Transaction> txn;
        Ok(db->BeginTransaction({}, {}, &txn));
        Require(txn->Put(*foreign, "key", "value").IsInvalidArgument(), "transaction buffered a foreign write");
        Require(txn->Get(*foreign, "key", &read).IsInvalidArgument(), "transaction read a foreign family");
        Ok(txn->Put(*a, "owned", "value"));
        Ok(txn->Commit());
    }
    std::atomic<bool> failed{false};
    std::thread writer([&] {
        for (size_t n = 0; n < 128; ++n) {
            axiom::WriteBatch batch;
            const auto value = std::to_string(n);
            if (!batch.Put(*a, "same", value).ok() || !batch.Put(*b, "same", value).ok() ||
                !db->Write({}, batch).ok()) failed = true;
        }
    });
    for (size_t n = 0; n < 128; ++n) {
        const axiom::ColumnFamilyHandle* families[]{a.get(), b.get()};
        axiom::Slice keys[]{"same", "same"};
        std::vector<uint8_t> values[2]; axiom::Status statuses[2];
        if (!db->MultiGet({}, families, keys, 2, values, statuses).ok() ||
            !(statuses[0].ok() || statuses[0].IsNotFound()) ||
            statuses[0].code() != statuses[1].code() || values[0] != values[1]) failed = true;
    }
    writer.join();
    Require(!failed, "cross-family atomic visibility failed");
}
}

int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-families-" + std::to_string(getpid()));
    try {
        Prefixes(); ModelAndReopen((root / "model").string()); AtomicFamilies((root / "atomic").string());
        ConditionalCatalog((root / "conditional").string());
        std::cout << "PASS family isolation, atomicity, iterators, drop, recovery and registry validation\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
