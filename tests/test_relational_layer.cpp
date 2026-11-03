#include "axiom/relational.h"
#include "relational_codec.h"
#include "axiom/encoding.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace r = axiom::relational;
namespace d = axiom::relational::detail;
namespace {
bool wal = true;
std::string test_context;
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
axiom::Options FixtureOptions() {
    // Existing column-family/transaction correctness geometry, never a benchmark profile.
    axiom::Options result; result.disable_wal = !wal; result.memory_budget_bytes = 8u << 20;
    result.memtable_shards = 2; result.adaptive_memtable_shards = false;
    result.memtable_bytes = 256u << 10; result.flush_threads = 2; result.compaction_threads = 2;
    result.k_l0 = 2; result.k_general = 2; result.routing_bits = 12; return result;
}
axiom::WriteOptions Writes() { axiom::WriteOptions options; options.sync = wal; return options; }
std::unique_ptr<r::Database> Open(const std::string& path) {
    std::unique_ptr<r::Database> db; Ok(r::Database::Open(FixtureOptions(), path, &db)); return db;
}
std::unique_ptr<r::Transaction> Begin(r::Database& db, bool serializable = false) {
    axiom::TransactionOptions options; options.serializable = serializable;
    std::unique_ptr<r::Transaction> tx; Ok(db.BeginTransaction(Writes(), options, &tx)); return tx;
}
r::Schema Accounts() {
    r::Schema schema; schema.name = "accounts";
    schema.columns = {{"id", r::Type::kUint64}, {"group", r::Type::kInt64},
        {"email", r::Type::kText, true}, {"balance", r::Type::kInt64}, {"payload", r::Type::kBytes}};
    schema.primary_key = {0};
    schema.indexes = {{"email", {2}, {}, true}, {"group_balance", {1, 0}, {3}, false}};
    return schema;
}
r::Row Account(uint64_t id, int64_t group = 0, int64_t balance = 0) {
    return {id, group, std::string("user-") + std::to_string(id), balance, std::string("\0binary\xff", 8)};
}
std::vector<r::Row> Scan(r::Transaction& tx, r::TableId table, const std::string& index = {}, const r::ScanOptions& options = {}) {
    std::unique_ptr<r::Cursor> cursor;
    Ok(index.empty() ? tx.Scan(table, options, &cursor) : tx.ScanIndex(table, index, options, &cursor));
    std::vector<r::Row> result;
    while (cursor->Valid()) { result.push_back(cursor->row()); cursor->Next(); }
    if (!cursor->status().ok()) {
        std::cerr << "scan failure: table=" << table << " index=" << index << " returned=" << result.size();
        const auto& key = cursor->primary_key();
        if (key.size() == 1 && std::holds_alternative<uint64_t>(key[0]))
            std::cerr << " primary=" << std::get<uint64_t>(key[0]);
        r::Row row;
        if (!key.empty()) std::cerr << " point=" << tx.Get(table, key, &row).ToString();
        std::cerr << '\n';
    }
    Ok(cursor->status()); return result;
}
void Codecs() {
    r::Schema schema{"types", {{"s", r::Type::kInt64}, {"u", r::Type::kUint64}, {"f", r::Type::kDouble},
        {"b", r::Type::kBool}, {"t", r::Type::kText}, {"x", r::Type::kBytes}, {"n", r::Type::kInt64, true}}, {0}, {}};
    Ok(d::ValidateSchema(schema));
    const auto columns = d::AllColumns(schema);
    const r::Row original{INT64_MIN, UINT64_MAX, -1.25, true, std::string("h\xc3\xa9llo"), std::string("a\0b\xff", 4), std::monostate{}};
    std::string encoded; Ok(d::EncodeRow(schema, columns, original, &encoded)); r::Row decoded;
    Ok(d::DecodeRow(schema, columns, encoded, &decoded)); Check(original == decoded, "typed row round trip");
    for (size_t n = 0; n < encoded.size(); ++n) Check(d::DecodeRow(schema, columns, {encoded.data(), n}, &decoded).IsCorruption(), "truncated row accepted");
    auto corrupt = encoded + "x"; Check(d::DecodeRow(schema, columns, corrupt, &decoded).IsCorruption(), "trailing row accepted");
    auto bad = original; bad[4] = std::string("\xc0\x80", 2); Check(d::ValidateRow(schema, bad).IsInvalidArgument(), "overlong UTF8 accepted");
    bad = original; bad[2] = std::numeric_limits<double>::infinity(); Check(d::ValidateRow(schema, bad).IsInvalidArgument(), "infinite float accepted");
    bad = original; bad[0] = std::monostate{}; Check(d::ValidateRow(schema, bad).IsInvalidArgument(), "NULL primary key accepted");
    const std::vector<std::pair<uint32_t, std::vector<r::Value>>> cases{
        {0, {int64_t{INT64_MIN}, int64_t{-1}, int64_t{0}, int64_t{1}, int64_t{INT64_MAX}}},
        {1, {uint64_t{0}, uint64_t{1}, uint64_t{UINT64_MAX}}},
        {2, {-1e200, -0.5, 0.0, 0.5, 1e200}}, {3, {false, true}},
        {5, {std::string{}, std::string("\0", 1), std::string("\0\xff", 2), std::string("a"), std::string("\xff", 1)}},
        {6, {std::monostate{}, int64_t{-1}, int64_t{0}}}};
    for (const auto& [column, values] : cases) {
        std::string previous; bool first = true;
        for (const auto& value : values) {
            std::string key; Ok(d::EncodeTuple(schema, {column}, {value}, true, &key));
            if (!first) Check(axiom::Slice(previous).compare(key) < 0, "tuple ordering differs from independent value order");
            size_t at = 0; r::Row fields; Ok(d::DecodeTuple(schema, {column}, key, &at, &fields));
            Check(at == key.size() && fields == r::Row{value}, "tuple round trip"); previous = key; first = false;
        }
    }
    std::string negative_zero, positive_zero;
    Ok(d::EncodeTuple(schema, {2}, {-0.0}, true, &negative_zero)); Ok(d::EncodeTuple(schema, {2}, {0.0}, true, &positive_zero));
    Check(negative_zero == positive_zero, "float zero not canonical");
}
void Crud(const std::string& path) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    auto invalid = Accounts(); invalid.name = "bad"; invalid.columns[0].nullable = true;
    r::TableId unused; Check(db->CreateTable(invalid, &unused).IsInvalidArgument(), "nullable primary definition accepted");
    auto tx = Begin(*db); Ok(tx->Insert(table, Account(1, 2, 100))); Ok(tx->Insert(table, Account(2, -1, 200)));
    r::Row value; Ok(tx->Get(table, {uint64_t{1}}, &value)); Check(value == Account(1, 2, 100), "read own insert");
    auto other = Begin(*db); Check(other->Get(table, {uint64_t{1}}, &value).IsNotFound(), "uncommitted insert visible"); Ok(other->Rollback());
    Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->SetSavePoint()); auto duplicate = Account(3); duplicate[2] = std::string("user-1");
    Check(tx->Insert(table, duplicate).IsInvalidArgument(), "unique violation accepted");
    Check(!tx->Commit().ok(), "failed statement committed partial changes"); Ok(tx->RollbackToSavePoint());
    Ok(tx->Insert(table, Account(3, 2, 300))); Ok(tx->Commit());
    tx = Begin(*db); auto null1 = Account(4), null2 = Account(5); null1[2] = std::monostate{}; null2[2] = std::monostate{};
    Ok(tx->Insert(table, null1)); Ok(tx->Insert(table, null2)); Ok(tx->Commit());
    tx = Begin(*db); auto rows = Scan(*tx, table); Check(rows.size() == 5, "primary scan count");
    r::ScanOptions bounds; bounds.lower = r::Row{int64_t{2}}; bounds.upper = bounds.lower; bounds.upper_inclusive = true; bounds.projection = {0, 1, 3};
    std::unique_ptr<r::Cursor> covering; Ok(tx->ScanIndex(table, "group_balance", bounds, &covering)); Check(covering->index_only(), "covering scan fetched base rows");
    Check(covering->Valid() && covering->row() == r::Row{uint64_t{1}, int64_t{2}, int64_t{100}}, "covering projection order");
    covering->Next(); Check(covering->Valid() && std::get<uint64_t>(covering->row()[0]) == 3, "covering primary suffix order");
    covering->Next(); Check(!covering->Valid(), "covering prefix escaped"); Ok(covering->status());
    bounds.projection.clear(); bounds.reverse = true; auto reverse = Scan(*tx, table, "group_balance", bounds);
    Check(reverse == std::vector<r::Row>{Account(3, 2, 300), Account(1, 2, 100)}, "non-covering reverse scan");
    r::Row keys[] = {{uint64_t{1}}, {uint64_t{999}}, {uint64_t{3}}}; r::Row values[3]; axiom::Status statuses[3];
    Ok(tx->MultiGet(table, keys, 3, values, statuses)); Check(statuses[0].ok() && statuses[1].IsNotFound() && statuses[2].ok(), "MultiGet statuses");
    Check(values[0] == Account(1, 2, 100) && values[2] == Account(3, 2, 300), "MultiGet values"); Ok(tx->Rollback());
    tx = Begin(*db); std::unique_ptr<r::Cursor> stable; Ok(tx->ScanIndex(table, "group_balance", {}, &stable));
    auto newer = Account(1, 8, 999); Ok(tx->Update(table, {uint64_t{1}}, newer));
    std::map<uint64_t, r::Row> captured;
    while (stable->Valid()) { captured.emplace(std::get<uint64_t>(stable->row()[0]), stable->row()); stable->Next(); }
    Ok(stable->status()); Check(captured.at(1) == Account(1, 2, 100), "index/base cursor views disagree after pending write");
    Ok(tx->Delete(table, {uint64_t{2}})); Ok(tx->Commit());
    tx = Begin(*db); Check(Scan(*tx, table, "group_balance").size() == 4, "index delete left dangling row"); Ok(tx->Rollback());
    Ok(db->Flush()); Ok(db->Close()); db.reset(); db = Open(path);
    r::TableId reopened; Ok(db->FindTable("accounts", &reopened)); Check(reopened == table, "table identity changed on reopen");
    tx = Begin(*db); Ok(tx->Get(table, {uint64_t{1}}, &value)); Check(value == newer, "reopen row mismatch");
    Check(Scan(*tx, table, "email").size() == 4, "unique index reopen mismatch"); Ok(tx->Rollback());
    Ok(db->DropTable(table)); Check(db->FindTable("accounts", &reopened).IsNotFound(), "dropped table found");
    Ok(db->CreateTable(Accounts(), &reopened)); Check(reopened > table, "table ID reused");
    tx = Begin(*db); Check(Scan(*tx, reopened).empty(), "recreated table inherited rows"); Ok(tx->Rollback()); Ok(db->Close());
}
void Concurrency(const std::string& path) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    auto left = Begin(*db), right = Begin(*db); auto a = Account(1), b = Account(2); a[2] = b[2] = std::string("same");
    Ok(left->Insert(table, a)); Ok(right->Insert(table, b));
    std::promise<void> start; auto ready = start.get_future().share();
    auto first = std::async(std::launch::async, [&] { ready.wait(); return left->Commit(); });
    auto second = std::async(std::launch::async, [&] { ready.wait(); return right->Commit(); }); start.set_value();
    auto sa = first.get(), sb = second.get(); Check(sa.ok() != sb.ok(), "two concurrent unique claims committed");
    Check((sa.ok() ? sb : sa).IsBusy(), "unique race failed for unexpected reason"); Ok(left->Rollback()); Ok(right->Rollback());
    auto tx = Begin(*db); Check(Scan(*tx, table).size() == 1 && Scan(*tx, table, "email").size() == 1, "unique race left partial index state"); Ok(tx->Rollback());
    auto old = Begin(*db); Ok(old->Insert(table, Account(99)));
    Ok(db->BeginIndex(table, {"balance", {3}, {1}}));
    Check(old->Commit().code() == axiom::Status::Code::kAborted, "old-schema commit crossed index activation"); Ok(old->Rollback());
    tx = Begin(*db); std::unique_ptr<r::Cursor> unavailable;
    Check(tx->ScanIndex(table, "balance", {}, &unavailable).code() == axiom::Status::Code::kIncomplete, "building index query accepted"); Ok(tx->Rollback());
    Ok(db->ResumeIndex(table, "balance"));
    tx = Begin(*db, true); auto before = Scan(*tx, table, "balance");
    auto writer = Begin(*db); Ok(writer->Insert(table, Account(50))); Ok(writer->Commit());
    Check(tx->Commit().IsBusy(), "serializable index predicate missed concurrent insert"); Ok(tx->Rollback());
    Check(before.size() == 1, "serializable snapshot changed"); Ok(db->Close());
}
// Backfill commits batches of index writes up to the engine's WAL envelope.
// Every index entry here encodes more than 8 bytes, so this many rows spans
// at least three batches and a hold/crash at the first progress report is
// mid-build.
uint64_t BackfillRows(r::Database& db) {
    uint64_t envelope = 0;
    Check(db.GetIntProperty("axiom.wal-max-bytes", &envelope) && envelope > 0, "WAL envelope property missing");
    return 3 * envelope / 8 + 3;
}
void InsertAccounts(r::Database& db, r::TableId table, uint64_t first, uint64_t last) {
    for (uint64_t n = first; n <= last;) {
        auto tx = Begin(db);
        for (const auto end = std::min(last, n + 255); n <= end; ++n) Ok(tx->Insert(table, Account(n, n % 3, n * 10)));
        Ok(tx->Commit());
    }
}
void Online(const std::string& path) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    const uint64_t rows = BackfillRows(*db); InsertAccounts(*db, table, 1, rows);
    Ok(db->BeginIndex(table, {"online", {3}, {1}}));
    std::promise<void> reached, release; auto resume = release.get_future().share(); uint64_t held = 0;
    auto build = std::async(std::launch::async, [&] { return db->ResumeIndex(table, "online", [&](uint64_t count) { if (!held) { held = count; reached.set_value(); resume.wait(); } }); });
    Check(reached.get_future().wait_for(std::chrono::seconds(20)) == std::future_status::ready, "index build did not reach hold point");
    Check(held < rows - 1, "index build hold point was not mid-build");
    // Race rows the held backfill has not copied yet, plus an insert before its cursor.
    auto writes = std::async(std::launch::async, [&] {
        auto update = Begin(*db); Ok(update->Update(table, {rows}, Account(rows, 2, 777)));
        Ok(update->Delete(table, {rows - 1})); Ok(update->Insert(table, Account(0, 2, 555))); return update->Commit();
    });
    const bool progressed = writes.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    release.set_value(); auto write_status = writes.get(), build_status = build.get();
    Check(progressed, "held index backfill blocked foreground writes"); Ok(write_status); Ok(build_status);
    auto tx = Begin(*db); auto base = Scan(*tx, table), indexed = Scan(*tx, table, "online");
    std::sort(base.begin(), base.end()); std::sort(indexed.begin(), indexed.end()); Check(base == indexed && base.size() == rows, "online build missed raced update/delete/earlier insert");
    std::unique_ptr<r::Cursor> old_cursor; Ok(tx->ScanIndex(table, "online", {}, &old_cursor));
    Ok(db->DropIndex(table, "online")); size_t old_count = 0; while (old_cursor->Valid()) { ++old_count; old_cursor->Next(); }
    Ok(old_cursor->status()); Check(old_count == rows, "drop broke existing index snapshot"); Ok(tx->Rollback());
    Ok(db->CreateIndex(table, {"online", {1}, {3}}));
    tx = Begin(*db); Check(Scan(*tx, table, "online").size() == rows, "recreated index inherited deleted generation"); Ok(tx->Rollback());
    Ok(db->BeginIndex(table, {"invalid_unique", {1}, {}, true}));
    Check(db->ResumeIndex(table, "invalid_unique").IsInvalidArgument(), "unique build accepted existing duplicates");
    tx = Begin(*db); std::unique_ptr<r::Cursor> cursor; Check(tx->ScanIndex(table, "invalid_unique", {}, &cursor).code() == axiom::Status::Code::kIncomplete, "failed unique build became ready"); Ok(tx->Rollback());
    Ok(db->DropIndex(table, "invalid_unique")); Ok(db->Close());
}
// Parallel builders split the table into key ranges: the result must equal a
// single-builder build, progress must count every copied row in order, and a
// duplicate whose rows sit in different ranges must still fail a unique build.
void ParallelBackfill(const std::string& path) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    // At least three envelope batches over 4 builders x 16 ranges; sized to the sanitizer suite timeout.
    const uint64_t rows = BackfillRows(*db); InsertAccounts(*db, table, 1, rows);
    Ok(db->BeginIndex(table, {"serial", {3}, {1}})); Ok(db->ResumeIndex(table, "serial", {}, 1));
    uint64_t reported = 0;
    Ok(db->BeginIndex(table, {"parallel", {3}, {1}}));
    Ok(db->ResumeIndex(table, "parallel", [&](uint64_t count) { Check(count > reported, "parallel progress went backwards"); reported = count; }, 4));
    Check(reported == rows, "parallel progress missed copied rows");
    auto tx = Begin(*db); auto base = Scan(*tx, table), serial = Scan(*tx, table, "serial"), parallel = Scan(*tx, table, "parallel");
    std::sort(base.begin(), base.end()); std::sort(serial.begin(), serial.end()); std::sort(parallel.begin(), parallel.end());
    Check(base.size() == rows && serial == base && parallel == base, "parallel build differs from base rows"); Ok(tx->Rollback());
    auto update = Begin(*db); Ok(update->Update(table, {rows}, Account(rows, 0, 10))); Ok(update->Commit());
    Ok(db->BeginIndex(table, {"unique_balance", {3}, {}, true}));
    Check(db->ResumeIndex(table, "unique_balance", {}, 4).IsInvalidArgument(), "parallel unique build accepted a cross-range duplicate");
    Ok(db->DropIndex(table, "unique_balance")); Ok(db->Close());
}
void Model(const std::string& path, bool legacy = false) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table)); std::map<uint64_t, r::Row> model;
    if (legacy) {
        // Switch only this empty fixture table to the retained v1 codec.
        Ok(db->Close()); db.reset();
        std::unique_ptr<axiom::DB> raw; Ok(axiom::DB::Open(FixtureOptions(), path, &raw));
        std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(raw->GetColumnFamily("axiom.relational.v1", &family));
        std::vector<uint8_t> bytes; Ok(raw->Get({}, *family, d::CatalogKey(), &bytes));
        auto catalog = nlohmann::json::parse(bytes); catalog["tables"][0]["storage_format"] = 1;
        Ok(raw->Put(Writes(), *family, d::CatalogKey(), catalog.dump()));
        Ok(raw->Close()); family.reset(); raw.reset(); db = Open(path);
    }
    std::mt19937_64 random(20261027);
    for (size_t step = 0; step < 800; ++step) {
        test_context = "Model step " + std::to_string(step);
        auto tx = Begin(*db); auto next = model;
        for (size_t n = 0; n < 1 + step % 5; ++n) {
            const uint64_t id = random() % 61;
            if (random() % 4 == 0) { Ok(tx->Delete(table, {id})); next.erase(id); }
            else { auto row = Account(id, int64_t(random() % 7) - 3, int64_t(random() % 10000)); Ok(tx->Upsert(table, row)); next[id] = row; }
        }
        if (step % 7 == 0) Ok(tx->Rollback()); else { Ok(tx->Commit()); model = std::move(next); }
        if (step % 40 == 0) {
            tx = Begin(*db); auto actual = Scan(*tx, table);
            std::vector<r::Row> expected; for (const auto& [key, value] : model) { (void)key; expected.push_back(value); }
            Check(actual == expected, "seeded primary model mismatch");
            auto indexed = Scan(*tx, table, "group_balance");
            std::sort(expected.begin(), expected.end(), [](const auto& a, const auto& b) { return std::tie(a[1], a[0]) < std::tie(b[1], b[0]); });
            Check(indexed == expected, "seeded automatic-index model mismatch"); Ok(tx->Rollback()); Ok(db->Flush());
        }
        if (step && step % 200 == 0) { Ok(db->Close()); db.reset(); db = Open(path); }
    }
    Ok(db->Close());
}
void AtomicTables(const std::string& path) {
    auto db = Open(path); r::TableId left, right;
    auto schema = Accounts(); schema.indexes[0].nulls_distinct = false;
    Ok(db->CreateTable(schema, &left)); schema.name = "other";
    Ok(db->CreateTable(schema, &right));
    auto tx = Begin(*db); auto row = Account(1); row[2] = std::monostate{};
    Ok(tx->Insert(left, row)); Ok(tx->Insert(right, row)); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->SetSavePoint()); Ok(tx->Update(right, {uint64_t{1}}, Account(1, 4, 800)));
    auto duplicate = Account(2); duplicate[2] = std::monostate{};
    Check(tx->Insert(left, duplicate).IsInvalidArgument(), "NULLS NOT DISTINCT constraint missed");
    Check(!tx->Commit().ok(), "cross-table partial transaction committed");
    Ok(tx->RollbackToSavePoint()); Ok(tx->Commit());
    tx = Begin(*db); r::TableId tables[] = {left, right};
    r::Row keys[] = {{uint64_t{1}}, {uint64_t{1}}}, rows[2]; axiom::Status statuses[2];
    Ok(tx->MultiGetForUpdate(tables, keys, 2, rows, statuses));
    Ok(statuses[0]); Ok(statuses[1]); Check(rows[0] == row && rows[1] == row, "cross-table rollback mismatch");
    auto writer = Begin(*db); Ok(writer->Update(right, keys[1], Account(1, 2, 100))); Ok(writer->Commit());
    Ok(tx->Update(left, keys[0], Account(1, 3, 200)));
    Check(tx->Commit().IsBusy(), "heterogeneous batch lost update-read validation"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->SetSavePoint());
    Check(tx->Update(left, {uint64_t{999}}, Account(999)).IsNotFound(), "missing update did not fail");
    Check(!tx->Commit().ok(), "failed missing update left committable transaction");
    Ok(tx->RollbackToSavePoint()); Ok(tx->Commit());
    axiom::TransactionOptions pessimistic; pessimistic.mode = axiom::TransactionOptions::Mode::kPessimistic;
    Ok(db->BeginTransaction(Writes(), pessimistic, &tx));
    Ok(tx->MultiGetForUpdate(left, keys, 1, rows, statuses)); Ok(statuses[0]);
    Ok(tx->Update(left, keys[0], Account(1, 5, 300))); Ok(tx->Commit());
    Ok(db->Close());
}
void InvalidCatalog(const std::string& root) {
    for (int test = 0; test < 10; ++test) {
        const auto path = root + "/" + std::to_string(test);
        auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
        auto tx = Begin(*db); Ok(tx->Insert(table, Account(1))); Ok(tx->Commit());
        tx.reset(); Ok(db->Close()); db.reset();
        std::unique_ptr<axiom::DB> raw; Ok(axiom::DB::Open(FixtureOptions(), path, &raw));
        std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(raw->GetColumnFamily("axiom.relational.v1", &family));
        std::vector<uint8_t> bytes; Ok(raw->Get({}, *family, d::CatalogKey(), &bytes));
        auto catalog = nlohmann::json::parse(bytes);
        if (test == 0) catalog["tables"] = nullptr;
        if (test == 1) catalog["tables"][0]["primary"][0] = uint64_t{1} << 32;
        if (test == 2) catalog["tables"][0]["columns"][0]["type"] = (uint64_t{1} << 32) + 1;
        if (test == 3) catalog["tables"][0]["indexes"][0]["state"] = (uint64_t{1} << 32) + 1;
        if (test == 4) catalog["garbage"].push_back({{"table", table}, {"index", 0}});
        if (test == 5) catalog["tables"][0]["indexes"][0]["id"] = 0;
        if (test == 7) catalog["format"] = 2; // Old FK reader must not see compact rows.
        if (test == 8) catalog["tables"][0]["storage_format"] = 0;
        if (test == 9) catalog["tables"][0]["storage_format"] = 3;
        if (test == 6) Ok(raw->Delete(Writes(), *family, d::CatalogKey()));
        else Ok(raw->Put(Writes(), *family, d::CatalogKey(), catalog.dump()));
        Ok(raw->Close()); family.reset(); raw.reset();
        const auto status = r::Database::Open(FixtureOptions(), path, &db);
        Check(status.IsCorruption() && !db, "malformed or missing catalog accepted");
    }
}
void CrashChild(const std::string& path, int stage) {
    wal = true; auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    const uint64_t rows = BackfillRows(*db); InsertAccounts(*db, table, 1, rows);
    Ok(db->BeginIndex(table, {"recover", {3}, {1}}));
    if (stage == 0) _exit(0);
    Ok(db->ResumeIndex(table, "recover", [&](uint64_t count) { if (stage == 1) _exit(count < rows ? 0 : 123); }));
    _exit(0);
}
void Recovery(const std::string& root, const char* executable) {
    if (!wal) return;
    for (int stage = 0; stage < 3; ++stage) {
        const auto path = root + "/crash-" + std::to_string(stage); const auto arg = std::to_string(stage);
        const pid_t child = fork(); Check(child >= 0, "fork failed");
        if (!child) { execl(executable, executable, "--crash-child", path.c_str(), arg.c_str(), static_cast<char*>(nullptr)); _exit(122); }
        int status = 0; Check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "crash child failed");
        auto db = Open(path); r::TableId table; Ok(db->FindTable("accounts", &table));
        r::Schema schema; Ok(db->DescribeTable(table, &schema));
        Check(schema.indexes.back().state == (stage == 2 ? r::IndexState::kReady : r::IndexState::kBuilding), "crash lost index publication state");
        Ok(db->ResumeIndex(table, "recover")); auto tx = Begin(*db); const uint64_t rows = BackfillRows(*db);
        Check(Scan(*tx, table).size() == rows && Scan(*tx, table, "recover").size() == rows, "crash/resume lost durable rows or indexes");
        Ok(tx->Rollback()); Ok(db->Close());
    }
}
#include "relational_compact_cases.h"
#include "relational_read_reuse_cases.h"
}
// Schema changes never block data transactions. A commit is held in flight
// after validating against the schema: BEGIN INDEX waits only for it, while a
// later transaction commits; READY waits for nothing. Both held commits publish
// and every row is indexed.
void SchemaChangesDoNotBlock(const std::string& path) {
    auto db = Open(path); r::TableId table; Ok(db->CreateTable(Accounts(), &table));
    const uint64_t rows = 512; InsertAccounts(*db, table, 1, rows);
    std::atomic<std::thread::id> hold{}; std::mutex held_mutex; std::condition_variable held_changed; bool entered = false, released = false;
    db->SetCommitTestHook([&] {
        if (std::this_thread::get_id() != hold.load()) return;
        std::unique_lock<std::mutex> lock(held_mutex); entered = true; held_changed.notify_all();
        held_changed.wait(lock, [&] { return released; });
    });
    const auto held_commit = [&](uint64_t id) {
        return std::async(std::launch::async, [&, id] {
            hold.store(std::this_thread::get_id());
            auto tx = Begin(*db); Ok(tx->Insert(table, Account(id, 1, 1))); return tx->Commit();
        });
    };
    const auto wait_entered = [&] {
        std::unique_lock<std::mutex> lock(held_mutex);
        Check(held_changed.wait_for(lock, std::chrono::seconds(20), [&] { return entered; }), "held commit did not reach its hook");
    };
    const auto release = [&] { std::lock_guard<std::mutex> lock(held_mutex); released = true; held_changed.notify_all(); };
    const auto reset = [&] { std::lock_guard<std::mutex> lock(held_mutex); entered = released = false; hold.store({}); };
    // BEGIN INDEX changes the table generation, so it waits for the held commit; a new one does not wait.
    auto first = held_commit(rows + 1); wait_entered();
    auto begin = std::async(std::launch::async, [&] { return db->BeginIndex(table, {"held", {3}, {1}}); });
    Check(begin.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout, "BEGIN INDEX ignored an in-flight commit");
    auto later = std::async(std::launch::async, [&] { auto tx = Begin(*db); Ok(tx->Insert(table, Account(rows + 2, 2, 2))); return tx->Commit(); });
    Check(later.wait_for(std::chrono::seconds(20)) == std::future_status::ready, "a schema change blocked a new transaction");
    auto later_status = later.get(); Check(later_status.ok() || later_status.code() == axiom::Status::Code::kAborted, "new transaction failed during a schema change");
    if (!later_status.ok()) { auto retry = Begin(*db); Ok(retry->Insert(table, Account(rows + 2, 2, 2))); Ok(retry->Commit()); }
    Check(begin.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout, "BEGIN INDEX finished before the in-flight commit");
    release(); Ok(first.get()); Ok(begin.get()); reset();
    // READY keeps the generation and waits for no in-flight commit.
    auto second = held_commit(rows + 3); wait_entered();
    auto build = std::async(std::launch::async, [&] { return db->ResumeIndex(table, "held", {}, 2); });
    Check(build.wait_for(std::chrono::seconds(20)) == std::future_status::ready, "READY waited for an in-flight commit");
    Ok(build.get()); release(); Ok(second.get()); reset();
    db->SetCommitTestHook({});
    auto tx = Begin(*db); auto base = Scan(*tx, table), indexed = Scan(*tx, table, "held");
    std::sort(base.begin(), base.end()); std::sort(indexed.begin(), indexed.end());
    Check(base.size() == rows + 3 && indexed == base, "held or later commits missing from the index"); Ok(tx->Rollback());
    Ok(db->Close());
}
int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--crash-child") CrashChild(argv[2], std::stoi(argv[3]));
        if (argc == 3 && std::string(argv[1]) == "--inspect-model") {
            auto db = Open(argv[2]); auto tx = Begin(*db); r::TableId table; Ok(db->FindTable("accounts", &table));
            auto base = Scan(*tx, table); std::map<uint64_t, r::Row> expected;
            for (const auto& row : base) expected.emplace(std::get<uint64_t>(row[0]), r::Row{row[0], row[1], row[3]});
            r::ScanOptions options; options.projection = {0, 1, 3};
            const auto indexed = Scan(*tx, table, "group_balance", options);
            size_t errors = 0;
            for (const auto& row : indexed) {
                auto id = std::get<uint64_t>(row[0]); const auto found = expected.find(id);
                if (found == expected.end() || found->second != row) {
                    ++errors; std::cerr << "persisted index mismatch id=" << id << " group=" << std::get<int64_t>(row[1])
                        << " balance=" << std::get<int64_t>(row[2]) << " base_exists=" << (found != expected.end()) << '\n';
                }
            }
            std::cout << "reopened model base=" << base.size() << " index=" << indexed.size() << " mismatches=" << errors << '\n';
            Ok(tx->Rollback()); Ok(db->Close()); return errors ? 1 : 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--wal-off") wal = false;
        auto temp = (std::filesystem::temp_directory_path() / "axiom-relational-fixture.XXXXXX").string();
        std::vector<char> name(temp.begin(), temp.end()); name.push_back(0); Check(mkdtemp(name.data()) != nullptr, "mkdtemp failed");
        const std::string root(name.data());
        std::cerr << "relational fixture: " << root << '\n';
        if (argc == 2 && (std::string(argv[1]) == "--model-legacy" || std::string(argv[1]) == "--model-compact")) {
            Model(root + "/model", std::string(argv[1]) == "--model-legacy");
            std::filesystem::remove_all(root); std::cout << "model PASS\n"; return 0;
        }
        test_context = "Codecs"; Codecs();
        test_context = "Crud"; Crud(root + "/crud");
        test_context = "Concurrency"; Concurrency(root + "/concurrency");
        test_context = "Online"; Online(root + "/online");
        test_context = "ParallelBackfill"; ParallelBackfill(root + "/parallel-backfill");
        test_context = "SchemaChangesDoNotBlock"; SchemaChangesDoNotBlock(root + "/schema-no-block");
        test_context = "Model"; Model(root + "/model");
        test_context = "AtomicTables"; AtomicTables(root + "/atomic");
        test_context = "ReadReuse"; ReadReuse(root + "/read-reuse");
        test_context = "ReadCacheAdmission"; ReadCacheAdmission(root + "/read-cache-admission");
        test_context = "StrictNativeInsert"; StrictNativeInsert(root + "/strict-insert");
        test_context = "StrictInsertSpecialValues"; StrictInsertSpecialValues(root + "/strict-insert-values");
        test_context = "ReuseForeignKeys"; ReuseForeignKeys(root + "/reuse-foreign-keys");
        test_context = "InvalidCatalog"; InvalidCatalog(root + "/invalid");
        test_context = "Recovery"; Recovery(root, argv[0]);
        test_context = "CompactCodecs"; CompactCodecs();
        test_context = "CompactStorage"; CompactStorage(root + "/compact");
        test_context = "LegacyCompatibility"; LegacyCompatibility(root + "/legacy");
        std::filesystem::remove_all(root); std::cout << "relational layer PASS (WAL " << (wal ? "on" : "off") << ")\n"; return 0;
    } catch (const std::exception& e) { std::cerr << "relational layer FAIL [" << test_context << "]: " << e.what() << '\n'; return 1; }
}
