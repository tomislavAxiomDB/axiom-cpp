#pragma once
// Seeded public-API model testing. All memory/geometry settings are the existing
// column-family correctness fixture, never a representative benchmark profile.
#include "axiom/db.h"
#include "storage_io.h"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
using Json = nlohmann::json;
using Values = std::map<std::string, std::string>;
using Model = std::map<uint32_t, Values>;
void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }

std::string Hex(const std::string& bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out; out.reserve(bytes.size() * 2);
    for (unsigned char byte : bytes) { out.push_back(digits[byte >> 4]); out.push_back(digits[byte & 15]); }
    return out;
}
std::string Unhex(const std::string& bytes) {
    Require(bytes.size() % 2 == 0, "odd encoded byte count");
    std::string out; out.reserve(bytes.size() / 2);
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        throw std::runtime_error("invalid encoded byte");
    };
    for (size_t i = 0; i < bytes.size(); i += 2) out.push_back(static_cast<char>((digit(bytes[i]) << 4) | digit(bytes[i + 1])));
    return out;
}
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "test.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer, std::vector<uint8_t>* out) const override {
        if (!older.empty()) out->insert(out->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) out->insert(out->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand, std::vector<uint8_t>* out) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
    }
};
axiom::Options Fixture(bool wal, const std::shared_ptr<const Append>& append) {
    axiom::Options options;
    options.disable_wal = !wal; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2; options.compaction_threads = 2;
    options.k_l0 = 2; options.k_general = 2; options.routing_bits = 12;
    options.merge_operators.emplace("default", append);
    return options;
}
void Expect(const axiom::Status& status, const std::vector<uint8_t>& actual, const Values& expected, const std::string& key) {
    const auto it = expected.find(key);
    if (it == expected.end()) Require(status.IsNotFound(), "expected missing key=" + Hex(key) + " status=" + status.ToString());
    else Require(status.ok() && std::string(actual.begin(), actual.end()) == it->second,
        "value mismatch key=" + Hex(key) + " expected=" + Hex(it->second) + " actual=" + Hex(std::string(actual.begin(), actual.end())) + " status=" + status.ToString());
}
void Walk(axiom::Iterator& cursor, const Values& expected) {
    cursor.SeekToFirst();
    for (const auto& [key, value] : expected) {
        Require(cursor.Valid() && cursor.key().ToString() == key && cursor.value().ToString() == value,
            "forward iterator mismatch key=" + Hex(key) + " status=" + cursor.status().ToString()); cursor.Next();
    }
    Require(!cursor.Valid() && cursor.status().ok(), "forward iterator extra/missing status");
    cursor.SeekToLast();
    for (auto it = expected.rbegin(); it != expected.rend(); ++it) {
        Require(cursor.Valid() && cursor.key().ToString() == it->first && cursor.value().ToString() == it->second,
            "reverse iterator mismatch key=" + Hex(it->first) + " status=" + cursor.status().ToString()); cursor.Prev();
    }
    Require(!cursor.Valid() && cursor.status().ok(), "reverse iterator extra/missing status");
}
const Values& View(const Model& model, uint32_t id) {
    static const Values empty;
    const auto found = model.find(id); return found == model.end() ? empty : found->second;
}
void Apply(Values& model, const Json& op) {
    const auto key = Unhex(op.at("key")); const auto kind = op.at("kind").get<std::string>();
    if (kind == "put") model[key] = Unhex(op.at("value"));
    else if (kind == "delete") model.erase(key);
    else if (kind == "merge") model[key] += Unhex(op.at("value"));
    else if (kind == "range") {
        const auto end = Unhex(op.at("end"));
        model.erase(model.lower_bound(key), model.lower_bound(end));
    } else throw std::runtime_error("unknown model mutation");
}

class Harness {
public:
    struct Saved { axiom::ReadOptions read; Model model; };
    std::filesystem::path root, directory;
    std::shared_ptr<const Append> append = std::make_shared<Append>();
    axiom::Options options;
    std::unique_ptr<axiom::storage::Mount> mount;
    std::unique_ptr<axiom::DB> db;
    std::array<std::unique_ptr<axiom::ColumnFamilyHandle>, 2> families;
    Model model;
    std::vector<Saved> snapshots;
    std::vector<std::string> keys;
    std::map<std::string, size_t> coverage;

    Harness(std::filesystem::path path, bool wal, bool pool, size_t snapshot_count, std::vector<std::string> domain, bool existing = false)
        : root(std::move(path)), directory(root / "db"), options(Fixture(wal, append)),
          snapshots(snapshot_count), keys(std::move(domain)) {
        if (existing) {
            options.create_if_missing = false;
            for (const auto* name : {"alpha", "beta"}) options.merge_operators.emplace(name, append);
        }
        if (pool) {
            const auto file = (root / "pool.bin").string();
            // Existing compatibility correctness pool capacity; no raw-device access.
            if (!existing) axiom::storage::CreatePrewrittenFile(file, 256ull << 20);
            mount = std::make_unique<axiom::storage::Mount>(directory.string(),
                axiom::storage::Options{axiom::storage::Backend::PrewrittenFile, file});
        }
        Ok(axiom::DB::Open(options, directory.string(), &db));
        for (size_t i = 0; i < families.size(); ++i) {
            const auto name = i == 0 ? "alpha" : "beta";
            axiom::ColumnFamilyOptions family; family.merge_operator = append;
            if (existing) Ok(db->GetColumnFamily(name, &families[i]));
            else Ok(db->CreateColumnFamily(name, family, &families[i]));
            options.merge_operators.emplace(name, append);
        }
    }
    const axiom::ColumnFamilyHandle& Family(size_t index) const {
        Require(index <= families.size(), "family index outside fixture");
        return index == 0 ? db->DefaultColumnFamily() : *families[index - 1];
    }
    void CheckFamily(const axiom::ReadOptions& read, const Model& expected, size_t family) {
        const auto& handle = Family(family); const auto& values = View(expected, handle.id());
        for (const auto& key : keys) {
            std::vector<uint8_t> actual; const auto status = db->Get(read, handle, key, &actual);
            Expect(status, actual, values, key);
        }
        auto cursor = db->NewIterator(read, handle); Walk(*cursor, values);
        for (const auto& key : keys) {
            cursor->Seek(key); const auto forward = values.lower_bound(key);
            Require(cursor->Valid() == (forward != values.end()), "Seek presence mismatch");
            if (forward != values.end()) Require(cursor->key().ToString() == forward->first && cursor->value().ToString() == forward->second, "Seek value mismatch");
            Ok(cursor->status());
            cursor->SeekForPrev(key); const auto reverse = values.upper_bound(key);
            Require(cursor->Valid() == (reverse != values.begin()), "SeekForPrev presence mismatch");
            if (reverse != values.begin()) Require(cursor->key().ToString() == std::prev(reverse)->first && cursor->value().ToString() == std::prev(reverse)->second, "SeekForPrev value mismatch");
            Ok(cursor->status());
        }
    }
    void CheckAll() {
        for (size_t i = 0; i <= families.size(); ++i) CheckFamily({}, model, i);
        for (const auto& saved : snapshots) if (saved.read.snapshot)
            for (size_t i = 0; i <= families.size(); ++i) CheckFamily(saved.read, saved.model, i);
    }
    void Reopen() {
        CheckAll(); snapshots.assign(snapshots.size(), {});
        families = {}; Ok(db->Close()); db.reset(); options.create_if_missing = false;
        Ok(axiom::DB::Open(options, directory.string(), &db));
        Ok(db->GetColumnFamily("alpha", &families[0])); Ok(db->GetColumnFamily("beta", &families[1]));
        CheckAll();
    }
    void Mutate(const Json& op, const axiom::WriteOptions& writes) {
        const auto& family = Family(op.at("family")); const auto key = Unhex(op.at("key"));
        const auto kind = op.at("kind").get<std::string>();
        if (kind == "put") Ok(db->Put(writes, family, key, Unhex(op.at("value"))));
        else if (kind == "merge") Ok(db->Merge(writes, family, key, Unhex(op.at("value"))));
        else if (kind == "delete") Ok(db->Delete(writes, family, key));
        else if (kind == "range") Ok(db->DeleteRange(writes, family, key, Unhex(op.at("end"))));
        else throw std::runtime_error("unknown native mutation");
        Apply(model[family.id()], op);
    }
    void Run(const Json& op);
};

void Harness::Run(const Json& op) {
    const auto kind = op.at("op").get<std::string>(); ++coverage[kind];
    axiom::WriteOptions writes; writes.sync = op.value("sync", false);
    Require(!writes.sync || !options.disable_wal, "sync requested in WAL-off fixture");
    if (kind == "mutate") Mutate(op.at("change"), writes);
    else if (kind == "batch") {
        axiom::WriteBatch batch; auto next = model;
        for (const auto& change : op.at("changes")) {
            const auto& family = Family(change.at("family")); const auto key = Unhex(change.at("key"));
            const auto type = change.at("kind").get<std::string>();
            if (type == "put") Ok(batch.Put(family, key, Unhex(change.at("value"))));
            else if (type == "delete") Ok(batch.Delete(family, key));
            else if (type == "merge") Ok(batch.Merge(family, key, Unhex(change.at("value"))));
            else if (type == "range") Ok(batch.DeleteRange(family, key, Unhex(change.at("end"))));
            else throw std::runtime_error("unknown batch mutation");
            Apply(next[family.id()], change);
        }
        axiom::WriteBatch decoded; Ok(decoded.SetContents(batch.Data()));
        Ok(db->Write(writes, decoded)); model.swap(next);
    } else if (kind == "snapshot") {
        auto& slot = snapshots.at(op.at("slot")); slot.read.snapshot = db->GetSnapshot(); slot.model = model;
    } else if (kind == "release") snapshots.at(op.at("slot")) = {};
    else if (kind == "flush") { Ok(db->Flush()); CheckAll(); }
    else if (kind == "compact") { Ok(db->CompactRange()); CheckAll(); }
    else if (kind == "reopen") Reopen();
    else if (kind == "check") CheckAll();
    else if (kind == "multiget") {
        const auto& asks = op.at("keys");
        std::vector<std::string> owned; for (const auto& ask : asks) owned.push_back(Unhex(ask.at("key")));
        std::vector<axiom::Slice> slices; std::vector<const axiom::ColumnFamilyHandle*> handles;
        for (size_t i = 0; i < asks.size(); ++i) { slices.emplace_back(owned[i]); handles.push_back(&Family(asks[i].at("family"))); }
        const auto& saved = snapshots.at(op.at("slot"));
        const auto& expected = saved.read.snapshot ? saved.model : model;
        std::vector<std::vector<uint8_t>> values(asks.size()); std::vector<axiom::Status> statuses(asks.size());
        Ok(db->MultiGet(saved.read, handles.data(), slices.data(), asks.size(), values.data(), statuses.data()));
        for (size_t i = 0; i < asks.size(); ++i) Expect(statuses[i], values[i], View(expected, handles[i]->id()), owned[i]);
    } else if (kind == "iterator") {
        const auto family = op.at("family").get<size_t>(); const auto& saved = snapshots.at(op.at("slot"));
        const auto begin = Unhex(op.at("begin")), end = Unhex(op.at("end"));
        auto read = saved.read; read.iterate_lower_bound = begin; read.iterate_upper_bound = end;
        const auto& all = View(saved.read.snapshot ? saved.model : model, Family(family).id());
        const Values expected(all.lower_bound(begin), all.lower_bound(end));
        auto cursor = db->NewIterator(read, Family(family));
        // Iterator ownership must preserve its initial view across a later write.
        Mutate(op.at("change"), writes); Walk(*cursor, expected);
    } else if (kind == "catalog") {
        const auto slot = op.at("family").get<size_t>(); Require(slot > 0, "cannot replace default family");
        const auto id = Family(slot).id(); const auto name = Family(slot).name();
        const auto expected = View(model, id); auto pinned = db->NewIterator({}, Family(slot));
        Ok(db->DropColumnFamily(Family(slot))); model.erase(id);
        Require(db->Put({}, Family(slot), "stale", "bad").IsInvalidArgument(), "stale family was writable");
        axiom::ColumnFamilyOptions cf; cf.merge_operator = append;
        Ok(db->CreateColumnFamily(name, cf, &families.at(slot - 1)));
        Require(Family(slot).id() > id, "catalog reused an id");
        Walk(*pinned, expected); CheckAll();
    } else if (kind == "transaction") {
        axiom::TransactionOptions tx_options;
        tx_options.mode = op.at("pessimistic").get<bool>() ? axiom::TransactionOptions::Mode::kPessimistic : axiom::TransactionOptions::Mode::kOptimistic;
        tx_options.serializable = op.at("serializable");
        std::unique_ptr<axiom::Transaction> tx; Ok(db->BeginTransaction(writes, tx_options, &tx));
        auto overlay = model; std::vector<Model> saves;
        for (const auto& change : op.at("changes")) {
            const auto type = change.at("kind").get<std::string>();
            if (type == "save") { Ok(tx->SetSavePoint()); saves.push_back(overlay); continue; }
            if (type == "rollback-save") {
                Require(!saves.empty(), "missing model savepoint"); Ok(tx->RollbackToSavePoint());
                overlay = std::move(saves.back()); saves.pop_back(); continue;
            }
            const auto& family = Family(change.at("family")); const auto key = Unhex(change.at("key"));
            if (type == "put") Ok(tx->Put(family, key, Unhex(change.at("value"))));
            else if (type == "delete") Ok(tx->Delete(family, key));
            else if (type == "merge") Ok(tx->Merge(family, key, Unhex(change.at("value"))));
            else throw std::runtime_error("unknown transaction mutation");
            Apply(overlay[family.id()], change);
            std::vector<uint8_t> value; const auto status = tx->Get(family, key, &value);
            Expect(status, value, View(overlay, family.id()), key);
        }
        for (size_t i = 0; i <= families.size(); ++i) {
            auto cursor = tx->NewIterator({}, Family(i)); Walk(*cursor, View(overlay, Family(i).id()));
        }
        if (op.at("abort").get<bool>()) Ok(tx->Rollback());
        else { Ok(tx->Commit()); model.swap(overlay); }
    } else throw std::runtime_error("unknown operation: " + kind);
}

Json Generate(uint64_t seed, size_t count, size_t key_count, size_t snapshot_count, size_t value_bytes, bool wal, bool pool) {
    Require(count && key_count >= 4 && snapshot_count && value_bytes, "nonzero workload dimensions and at least four keys required");
    std::mt19937_64 random(seed);
    std::vector<std::string> keys{""};
    for (size_t i = 1; i < key_count; ++i) {
        std::string key;
        for (int shift = 56; shift >= 0; shift -= 8) key.push_back(static_cast<char>((uint64_t{i} >> shift) & 255));
        key.push_back('\xff'); keys.push_back(std::move(key));
    }
    Json result = {{"schema", "axiom-public-model-v1"}, {"seed", seed}, {"wal", wal}, {"pool", pool},
        {"snapshot_count", snapshot_count}, {"keys", Json::array()}, {"operations", Json::array()}};
    for (const auto& key : keys) result["keys"].push_back(Hex(key));
    const auto value = [&] {
        std::string bytes(random() % (value_bytes + 1), '\0');
        for (auto& byte : bytes) byte = static_cast<char>(random() & 255);
        return Hex(bytes);
    };
    const auto change = [&](bool ranges) {
        const auto kind = random() % (ranges ? 4 : 3);
        auto key = random() % keys.size();
        Json op = {{"family", random() % 3}, {"key", Hex(keys[key])}};
        if (kind == 0) { op["kind"] = "put"; op["value"] = value(); }
        else if (kind == 1) op["kind"] = "delete";
        else if (kind == 2) { op["kind"] = "merge"; op["value"] = value(); }
        else {
            auto end = random() % keys.size();
            if (key > end) std::swap(key, end);
            if (key == end) { if (end + 1 < keys.size()) ++end; else --key; }
            op["kind"] = "range"; op["key"] = Hex(keys[key]); op["end"] = Hex(keys[end]);
        }
        return op;
    };
    const std::array<const char*, 13> kinds{"mutate", "mutate", "batch", "snapshot", "release", "flush",
        "compact", "reopen", "check", "multiget", "iterator", "catalog", "transaction"};
    for (size_t step = 0; step < count; ++step) {
        // The first cycle covers every operation class; later order is seeded.
        const std::string kind = kinds[step < kinds.size() ? step : random() % kinds.size()];
        Json op = {{"op", kind}, {"sync", wal && bool(random() % 2)}};
        if (kind == "mutate") op["change"] = change(true);
        else if (kind == "batch") {
            op["changes"] = Json::array();
            for (size_t i = 0; i < 4; ++i) op["changes"].push_back(change(true));
        } else if (kind == "snapshot" || kind == "release") op["slot"] = random() % snapshot_count;
        else if (kind == "multiget") {
            op["slot"] = random() % snapshot_count; op["keys"] = Json::array();
            for (size_t i = 0; i < 3; ++i) op["keys"].push_back({{"family", random() % 3}, {"key", Hex(keys[random() % keys.size()])}});
            op["keys"].push_back(op["keys"][0]); // Preserve duplicate/result ordering.
        } else if (kind == "iterator") {
            auto begin = random() % keys.size(), end = random() % keys.size();
            if (begin > end) std::swap(begin, end);
            op["begin"] = Hex(keys[begin]); op["end"] = Hex(keys[end]);
            op["family"] = random() % 3; op["slot"] = random() % snapshot_count; op["change"] = change(false);
        } else if (kind == "catalog") op["family"] = 1 + random() % 2;
        else if (kind == "transaction") {
            op["pessimistic"] = bool(random() % 2); op["serializable"] = bool(random() % 2); op["abort"] = bool(random() % 2);
            op["changes"] = Json::array({change(false), {{"kind", "save"}}, change(false), {{"kind", "rollback-save"}}, change(false)});
        }
        result["operations"].push_back(std::move(op));
    }
    result["operations"].push_back({{"op", "check"}});
    result["operations"].push_back({{"op", "reopen"}});
    return result;
}

void Save(const std::filesystem::path& path, const Json& value) {
    std::ofstream output(path); output.exceptions(std::ios::badbit | std::ios::failbit);
    output << value.dump(2) << '\n';
}
} // namespace
