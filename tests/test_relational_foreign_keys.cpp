#include "axiom/relational.h"
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace r = axiom::relational;
namespace {
bool wal = true;
std::string context;
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
axiom::Options Options() {
    // The established relational correctness fixture, not a benchmark profile.
    axiom::Options result; result.disable_wal = !wal; result.memory_budget_bytes = 8u << 20;
    result.memtable_shards = 2; result.adaptive_memtable_shards = false;
    result.memtable_bytes = 256u << 10; result.flush_threads = result.compaction_threads = 2;
    result.k_l0 = result.k_general = 2; result.routing_bits = 12; return result;
}
std::unique_ptr<r::Database> Open(const std::string& path) {
    std::unique_ptr<r::Database> db; Ok(r::Database::Open(Options(), path, &db)); return db;
}
std::unique_ptr<r::Transaction> Begin(r::Database& db, bool pessimistic = false, bool serializable = false) {
    axiom::WriteOptions write; write.sync = wal;
    axiom::TransactionOptions options; options.serializable = serializable;
    if (pessimistic) { options.mode = axiom::TransactionOptions::Mode::kPessimistic; options.lock_timeout_ms = 0; }
    std::unique_ptr<r::Transaction> tx; Ok(db.BeginTransaction(write, options, &tx)); return tx;
}
struct Tables { r::TableId parent = 0, child = 0; };
Tables Create(r::Database& db) {
    Tables tables;
    Ok(db.CreateTable({"parents", {{"id", r::Type::kUint64}, {"code", r::Type::kBytes, true}},
        {0}, {{"code", {1}, {}, true}}}, &tables.parent));
    Ok(db.CreateTable({"children", {{"id", r::Type::kUint64}, {"parent", r::Type::kUint64, true},
        {"code", r::Type::kBytes, true}}, {0}, {{"parent", {1}}, {"code", {2}}},
        {{"parent", {1}, tables.parent, {0}}, {"code", {2}, tables.parent, {1}}}}, &tables.child));
    return tables;
}
std::vector<r::Row> Rows(r::Transaction& tx, r::TableId id, const std::string& index = {}) {
    std::unique_ptr<r::Cursor> cursor;
    Ok(index.empty() ? tx.Scan(id, {}, &cursor) : tx.ScanIndex(id, index, {}, &cursor));
    std::vector<r::Row> result;
    while (cursor->Valid()) { result.push_back(cursor->row()); cursor->Next(); }
    Ok(cursor->status()); return result;
}
void Restore(const std::string& path) {
    auto db = Open(path); const auto ids = Create(*db);
    const std::string code("a\0\xff", 3);
    auto tx = Begin(*db); Ok(tx->Insert(ids.parent, {uint64_t{1}, code})); Ok(tx->Commit());
    for (bool pessimistic : {false, true}) for (bool serializable : {false, true}) {
        // A final restored primary key and unique key make both previously
        // recorded child-absence requirements obsolete, even after savepoints.
        tx = Begin(*db, pessimistic, serializable);
        Ok(tx->Delete(ids.parent, {uint64_t{1}})); Ok(tx->SetSavePoint());
        Ok(tx->Insert(ids.parent, {uint64_t{1}, std::string("temporary")}));
        Ok(tx->RollbackToSavePoint());
        Ok(tx->Insert(ids.parent, {uint64_t{1}, code}));
        Ok(tx->Insert(ids.child, {uint64_t{1}, uint64_t{1}, code}));
        Ok(tx->Commit());
        tx = Begin(*db, pessimistic, serializable);
        Check(tx->Delete(ids.parent, {uint64_t{1}}).IsInvalidArgument(), "restored parent bypassed RESTRICT");
        Check(!tx->Commit().ok(), "failed RESTRICT statement committed"); Ok(tx->Rollback());
        tx = Begin(*db, pessimistic, serializable); Ok(tx->Delete(ids.child, {uint64_t{1}})); Ok(tx->Commit());

        // Restore the referenced UNIQUE tuple under a different base-row owner.
        tx = Begin(*db, pessimistic, serializable); Ok(tx->Delete(ids.parent, {uint64_t{1}}));
        Ok(tx->Insert(ids.parent, {uint64_t{2}, code}));
        Ok(tx->Insert(ids.child, {uint64_t{2}, uint64_t{2}, code})); Ok(tx->Commit());
        tx = Begin(*db); Ok(tx->Delete(ids.child, {uint64_t{2}}));
        Ok(tx->Delete(ids.parent, {uint64_t{2}})); Ok(tx->Insert(ids.parent, {uint64_t{1}, code})); Ok(tx->Commit());

        // Change a unique key away and back before adding its child.
        tx = Begin(*db, pessimistic, serializable);
        Ok(tx->Update(ids.parent, {uint64_t{1}}, {uint64_t{1}, std::string("away")}));
        Ok(tx->Update(ids.parent, {uint64_t{1}}, {uint64_t{1}, code}));
        Ok(tx->Insert(ids.child, {uint64_t{3}, std::monostate{}, code})); Ok(tx->Commit());
        tx = Begin(*db); Ok(tx->Delete(ids.child, {uint64_t{3}})); Ok(tx->Commit());
    }
    Ok(db->Flush()); Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Check(Rows(*tx, ids.parent) == std::vector<r::Row>{{uint64_t{1}, code}}, "restored parent did not persist");
    Check(Rows(*tx, ids.child).empty(), "child cleanup did not persist"); Ok(tx->Rollback()); Ok(db->Close());
}
void Races(const std::string& path) {
    auto db = Open(path); const auto ids = Create(*db);
    uint64_t next = 1;
    for (bool unique : {false, true}) for (unsigned order = 0; order < 3; ++order) {
        const auto id = next++; const auto code = std::string("code-") + std::to_string(id);
        auto seed = Begin(*db); Ok(seed->Insert(ids.parent, {id, code})); Ok(seed->Commit());
        auto child = Begin(*db), parent = Begin(*db);
        Ok(child->Insert(ids.child, {id, unique ? r::Value(std::monostate{}) : r::Value(id),
            unique ? r::Value(code) : r::Value(std::monostate{})}));
        Ok(parent->Delete(ids.parent, {id})); // Snapshot sees no committed child yet.
        axiom::Status a, b;
        if (order == 0) { a = child->Commit(); b = parent->Commit(); }
        else if (order == 1) { b = parent->Commit(); a = child->Commit(); }
        else {
            std::promise<void> go; auto start = go.get_future().share();
            auto first = std::async(std::launch::async, [&] { start.wait(); return child->Commit(); });
            auto second = std::async(std::launch::async, [&] { start.wait(); return parent->Commit(); });
            go.set_value(); a = first.get(); b = second.get();
        }
        Check(a.ok() != b.ok(), "parent deletion and referencing insertion both committed or both failed");
        Check((a.ok() || a.IsBusy()) && (b.ok() || b.IsBusy()), "unexpected FK race status");
        if (!a.ok()) Ok(child->Rollback()); if (!b.ok()) Ok(parent->Rollback());
        auto check = Begin(*db); r::Row row;
        const auto p = check->Get(ids.parent, {id}, &row), c = check->Get(ids.child, {id}, &row);
        Check(a.ok() ? p.ok() && c.ok() : p.IsNotFound() && c.IsNotFound(), "race committed an orphan");
        Ok(check->Rollback());
    }
    // Pessimistic existence checks must acquire the parent key before a
    // conflicting delete can even be staged. Reverse the order as well.
    for (bool unique : {false, true}) for (bool delete_first : {false, true}) {
        const auto id = next++; const auto code = std::string("code-") + std::to_string(id);
        auto seed = Begin(*db); Ok(seed->Insert(ids.parent, {id, code})); Ok(seed->Commit());
        auto child = Begin(*db, true), parent = Begin(*db, true);
        const r::Row row{id, unique ? r::Value(std::monostate{}) : r::Value(id),
            unique ? r::Value(code) : r::Value(std::monostate{})};
        if (delete_first) {
            Ok(parent->Delete(ids.parent, {id}));
            Check(!child->Insert(ids.child, row).ok(), "pessimistic child ignored parent deletion ownership");
            Ok(child->Rollback()); Ok(parent->Commit());
        } else {
            Ok(child->Insert(ids.child, row));
            Check(!parent->Delete(ids.parent, {id}).ok(), "pessimistic delete ignored parent existence ownership");
            Ok(parent->Rollback()); Ok(child->Commit());
        }
    }
    Ok(db->Close());
}
void CompositeAndSelf(const std::string& path) {
    auto db = Open(path); r::TableId parent, child, self;
    Ok(db->CreateTable({"composite-parent", {{"key", r::Type::kBytes}, {"part", r::Type::kInt64}}, {1, 0}}, &parent));
    Ok(db->CreateTable({"composite-child", {{"id", r::Type::kUint64}, {"part", r::Type::kInt64, true},
        {"key", r::Type::kBytes, true}}, {0}, {{"parent", {1, 2}}}, {{"parent", {1, 2}, parent, {1, 0}}}}, &child));
    const std::vector<std::string> keys{std::string{}, std::string("\0\xff\0", 3), std::string(8192, '\xff')};
    for (size_t n = 0; n < keys.size(); ++n) {
        const r::Row pk{int64_t{-7}, keys[n]};
        auto tx = Begin(*db); Ok(tx->Insert(parent, {keys[n], int64_t{-7}}));
        Ok(tx->Insert(child, {uint64_t(n), int64_t{-7}, keys[n]})); Ok(tx->Commit());
        tx = Begin(*db); Check(tx->Delete(parent, pk).IsInvalidArgument(), "composite byte parent bypassed RESTRICT"); Ok(tx->Rollback());
        tx = Begin(*db); Ok(tx->Delete(child, {uint64_t(n)})); Ok(tx->Delete(parent, pk)); Ok(tx->Commit());
    }
    auto tx = Begin(*db);
    Ok(tx->Insert(child, {uint64_t{100}, std::monostate{}, std::string("no parent")}));
    Ok(tx->Insert(child, {uint64_t{101}, int64_t{42}, std::monostate{}})); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->SetSavePoint());
    Check(tx->Insert(child, {uint64_t{102}, int64_t{42}, std::string("no parent")}).IsInvalidArgument(), "orphan accepted");
    Check(!tx->Commit().ok(), "failed child insertion committed private index entries");
    Ok(tx->RollbackToSavePoint()); Ok(tx->Insert(child, {uint64_t{102}, std::monostate{}, std::monostate{}})); Ok(tx->Commit());
    Ok(db->CreateTable({"self", {{"id", r::Type::kUint64}, {"parent", r::Type::kUint64, true}},
        {0}, {{"parent", {1}}}, {{"parent", {1}, 0, {0}}}}, &self));
    tx = Begin(*db); Ok(tx->Insert(self, {uint64_t{1}, uint64_t{1}})); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->Delete(self, {uint64_t{1}}));
    Ok(tx->Insert(self, {uint64_t{1}, uint64_t{1}})); Ok(tx->Insert(self, {uint64_t{2}, uint64_t{1}})); Ok(tx->Commit());
    tx = Begin(*db); Check(tx->Delete(self, {uint64_t{1}}).IsInvalidArgument(), "self parent deletion ignored another child"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->Delete(self, {uint64_t{2}})); Ok(tx->Delete(self, {uint64_t{1}})); Ok(tx->Commit());
    Ok(db->Flush()); Ok(db->Close()); db.reset(); db = Open(path);
    tx = Begin(*db); Check(Rows(*tx, child).size() == 3 && Rows(*tx, child, "parent").size() == 3,
        "nullable composite index state did not persist");
    Check(Rows(*tx, self).empty(), "self-reference delete did not persist"); Ok(tx->Rollback()); Ok(db->Close());
}
void SchemaChanges(const std::string& path) {
    auto db = Open(path); const auto ids = Create(*db);
    Check(db->DropIndex(ids.parent, "code").IsInvalidArgument(), "referenced unique index dropped");
    Check(db->DropIndex(ids.child, "parent").IsInvalidArgument(), "required child lookup index dropped");
    Check(db->DropTable(ids.parent).IsInvalidArgument(), "referenced parent table dropped");
    auto tx = Begin(*db); Ok(tx->Insert(ids.parent, {uint64_t{1}, std::string("one")})); Ok(tx->Commit());
    auto old = Begin(*db); Ok(old->Delete(ids.parent, {uint64_t{1}}));
    r::TableId another;
    Ok(db->CreateTable({"another-child", {{"id", r::Type::kUint64}, {"parent", r::Type::kUint64}},
        {0}, {{"parent", {1}}}, {{"parent", {1}, ids.parent, {}}}}, &another));
    tx = Begin(*db); Ok(tx->Insert(another, {uint64_t{1}, uint64_t{1}})); Ok(tx->Commit());
    Check(old->Commit().code() == axiom::Status::Code::kAborted, "old parent schema bypassed new incoming FK"); Ok(old->Rollback());
    r::Schema invalid{"invalid", {{"id", r::Type::kUint64}, {"parent", r::Type::kUint64}},
        {0}, {}, {{"parent", {1}, ids.parent, {0}}}};
    r::TableId unused;
    Check(db->CreateTable(invalid, &unused).IsInvalidArgument(), "unindexed child FK accepted");
    invalid.indexes = {{"parent", {1}}}; invalid.foreign_keys[0].referenced_columns = {1};
    Check(db->CreateTable(invalid, &unused).IsInvalidArgument(), "mismatched FK types accepted");
    invalid.foreign_keys[0].referenced_columns = {99};
    Check(db->CreateTable(invalid, &unused).IsInvalidArgument(), "invalid parent ordinal accepted");
    invalid.foreign_keys[0].referenced_table = UINT64_MAX;
    Check(db->CreateTable(invalid, &unused).IsInvalidArgument(), "missing parent accepted");
    // Failed DDL must not poison the catalog or publish partial garbage records.
    Ok(db->Close()); db.reset(); db = Open(path);
    r::Schema schema; Ok(db->DescribeTable(ids.child, &schema)); Check(schema.foreign_keys.size() == 2, "FK catalog did not reopen");
    tx = Begin(*db); Check(tx->Delete(ids.parent, {uint64_t{1}}).IsInvalidArgument(), "reopened incoming FK missing"); Ok(tx->Rollback());
    Ok(db->DropTable(another)); Ok(db->DropTable(ids.child)); Ok(db->DropTable(ids.parent)); Ok(db->Close());
}
void Model(const std::string& path) {
    auto db = Open(path); const auto ids = Create(*db);
    std::map<uint64_t, r::Row> parents, children;
    std::mt19937_64 random(20261030);
    const auto verify = [&] {
        auto tx = Begin(*db);
        for (bool is_parent : {true, false}) {
            const auto id = is_parent ? ids.parent : ids.child;
            std::vector<r::Row> expected;
            for (const auto& pair : is_parent ? parents : children) expected.push_back(pair.second);
            for (const auto& index : is_parent ? std::vector<std::string>{"", "code"} :
                                                 std::vector<std::string>{"", "parent", "code"}) {
                auto actual = Rows(*tx, id, index); std::sort(actual.begin(), actual.end());
                Check(actual == expected, "row/index state differs from independent FK model");
            }
        }
        Ok(tx->Rollback());
    };
    for (unsigned step = 0; step < 256; ++step) {
        auto next_parents = parents, next_children = children;
        auto tx = Begin(*db); const bool savepoint = step % 11 == 0;
        if (savepoint) Ok(tx->SetSavePoint());
        const uint64_t parent = random() % 16, child = random() % 32;
        bool valid = true; axiom::Status status;
        switch (random() % 4) {
        case 0: {
            const r::Row row{parent, std::string("p") + std::to_string(parent)};
            status = tx->Upsert(ids.parent, row); next_parents[parent] = row; break;
        }
        case 1: {
            const bool nullable = random() % 5 == 0;
            const r::Row row{child, nullable ? r::Value(std::monostate{}) : r::Value(parent),
                nullable ? r::Value(std::monostate{}) : r::Value(std::string("p") + std::to_string(parent))};
            valid = nullable || parents.count(parent); status = tx->Upsert(ids.child, row);
            next_children[child] = row; break;
        }
        case 2:
            status = tx->Delete(ids.child, {child}); next_children.erase(child); break;
        default:
            for (const auto& [id, row] : children) {
                (void)id;
                if (std::holds_alternative<uint64_t>(row[1]) && std::get<uint64_t>(row[1]) == parent) valid = false;
            }
            status = tx->Delete(ids.parent, {parent}); next_parents.erase(parent); break;
        }
        Check(valid ? status.ok() : status.IsInvalidArgument(), "FK result differs from independent model");
        if (savepoint) { Ok(tx->RollbackToSavePoint()); Ok(tx->Commit()); }
        else if (!valid) { Check(!tx->Commit().ok(), "model constraint failure committed"); Ok(tx->Rollback()); }
        else if (step % 7 == 0) Ok(tx->Rollback());
        else { Ok(tx->Commit()); parents = std::move(next_parents); children = std::move(next_children); }
        if (step % 32 == 31) { verify(); Ok(db->Flush()); }
        if (step % 64 == 63) { Ok(db->Close()); db.reset(); db = Open(path); verify(); }
    }
    verify(); Ok(db->Close());
}
void CrashChild(const std::string& path, unsigned stage) {
    wal = true; auto db = Open(path); const auto ids = Create(*db);
    auto tx = Begin(*db); Ok(tx->Insert(ids.parent, {uint64_t{1}, std::string("before")}));
    Ok(tx->Insert(ids.child, {uint64_t{1}, uint64_t{1}, std::string("before")})); Ok(tx->Commit());
    if (stage == 0) _exit(0);
    tx = Begin(*db);
    if (stage == 2) {
        Check(tx->Insert(ids.child, {uint64_t{2}, uint64_t{999}, std::string("missing")}).IsInvalidArgument(),
            "crash fixture orphan accepted");
        _exit(0); // Failed private row/index updates must not recover.
    }
    Ok(tx->Delete(ids.child, {uint64_t{1}})); Ok(tx->Delete(ids.parent, {uint64_t{1}}));
    if (stage == 1) {
        Ok(tx->Insert(ids.parent, {uint64_t{1}, std::string("after")}));
        Ok(tx->Insert(ids.child, {uint64_t{1}, uint64_t{1}, std::string("after")}));
    }
    Ok(tx->Commit()); _exit(0);
}
void Recovery(const std::string& path, const char* executable) {
    if (!wal) return;
    for (unsigned stage = 0; stage < 4; ++stage) {
        const auto directory = path + "/" + std::to_string(stage), arg = std::to_string(stage);
        const auto child = fork(); Check(child >= 0, "fork failed");
        if (!child) { execl(executable, executable, "--crash-child", directory.c_str(), arg.c_str(), static_cast<char*>(nullptr)); _exit(122); }
        int result = 0;
        Check(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 0, "crash fixture failed");
        auto db = Open(directory); Tables ids; Ok(db->FindTable("parents", &ids.parent)); Ok(db->FindTable("children", &ids.child));
        auto tx = Begin(*db); const auto parents = Rows(*tx, ids.parent), children = Rows(*tx, ids.child);
        if (stage == 3) Check(parents.empty() && children.empty(), "durable FK deletion did not recover");
        else {
            const std::string code = stage == 1 ? "after" : "before";
            Check(parents == std::vector<r::Row>{{uint64_t{1}, code}} &&
                children == std::vector<r::Row>{{uint64_t{1}, uint64_t{1}, code}}, "atomic FK state did not recover");
            Check(Rows(*tx, ids.parent, "code") == parents && Rows(*tx, ids.child, "parent") == children &&
                Rows(*tx, ids.child, "code") == children, "FK index state did not recover");
        }
        Ok(tx->Rollback()); tx = Begin(*db);
        Check(tx->Insert(ids.child, {uint64_t{2}, uint64_t{999}, std::monostate{}}).IsInvalidArgument(), "recovered FK not enforced");
        Ok(tx->Rollback()); Ok(db->Close());
    }
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--crash-child") CrashChild(argv[2], std::stoul(argv[3]));
        if (argc == 2 && std::string(argv[1]) == "--wal-off") wal = false;
        auto pattern = (std::filesystem::temp_directory_path() / "axiom-fk-fixture.XXXXXX").string();
        std::vector<char> name(pattern.begin(), pattern.end()); name.push_back(0);
        Check(mkdtemp(name.data()) != nullptr, "mkdtemp failed"); const std::string root(name.data());
        std::cerr << "foreign-key fixture: " << root << '\n';
        context = "Restore"; Restore(root + "/restore");
        context = "Races"; Races(root + "/races");
        context = "CompositeAndSelf"; CompositeAndSelf(root + "/composite-self");
        context = "SchemaChanges"; SchemaChanges(root + "/schema");
        context = "Model"; Model(root + "/model");
        context = "Recovery"; Recovery(root + "/recovery", argv[0]);
        std::filesystem::remove_all(root);
        std::cout << "relational foreign keys PASS\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "relational foreign keys FAIL [" << context << "]: " << error.what() << '\n'; return 1;
    }
}
