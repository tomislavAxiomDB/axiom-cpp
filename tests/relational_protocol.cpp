// Bounded conformance-test transport. Representative throughput uses native
// workload drivers, not this JSON protocol or its materialized scan responses.
#include "axiom/relational.h"
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <unistd.h>

namespace r = axiom::relational;
using Json = nlohmann::json;
namespace {
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Unhex(const std::string& text) {
    if (text.size() % 2) throw std::invalid_argument("odd hex length");
    auto digit = [](char c) -> unsigned { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; throw std::invalid_argument("invalid hex"); };
    std::string bytes; for (size_t n = 0; n < text.size(); n += 2) bytes.push_back(char((digit(text[n]) << 4) | digit(text[n + 1]))); return bytes;
}
std::string Hex(const std::string& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string hex;
    for (unsigned char c : bytes) { hex.push_back(digits[c >> 4]); hex.push_back(digits[c & 15]); } return hex;
}
r::Value Value(const Json& value, r::Type type) {
    if (value.is_null()) return std::monostate{};
    switch (type) {
    case r::Type::kInt64: return value.get<int64_t>();
    case r::Type::kUint64: return value.get<uint64_t>();
    case r::Type::kDouble: return value.get<double>();
    case r::Type::kBool: return value.get<bool>();
    case r::Type::kText: return value.get<std::string>();
    case r::Type::kBytes: return Unhex(value.at("bytes").get<std::string>());
    }
    throw std::invalid_argument("unknown field type");
}
r::Row Row(const Json& values, const r::Schema& schema, const std::vector<uint32_t>& columns) {
    if (!values.is_array() || values.size() > columns.size()) throw std::invalid_argument("invalid row arity");
    r::Row row; for (size_t n = 0; n < values.size(); ++n) row.push_back(Value(values[n], schema.columns.at(columns[n]).type)); return row;
}
Json Output(const r::Row& values, const r::Schema& schema, const std::vector<uint32_t>& columns) {
    Json result = Json::array();
    for (size_t n = 0; n < values.size(); ++n) {
        const auto& value = values[n];
        if (std::holds_alternative<std::monostate>(value)) result.push_back(nullptr);
        else if (schema.columns.at(columns.at(n)).type == r::Type::kBytes) result.push_back({{"bytes", Hex(std::get<std::string>(value))}});
        else std::visit([&](const auto& field) { using T = std::decay_t<decltype(field)>; if constexpr (!std::is_same_v<T, std::monostate>) result.push_back(field); }, value);
    }
    return result;
}
r::Index Index(const Json& value) {
    r::Index index; index.name = value.at("name"); index.columns = value.at("columns").get<std::vector<uint32_t>>();
    index.include = value.value("include", std::vector<uint32_t>{}); index.unique = value.value("unique", false);
    index.nulls_distinct = value.value("nulls_distinct", true); return index;
}
r::Schema Schema(const Json& value) {
    r::Schema schema; schema.name = value.at("name"); schema.primary_key = value.at("primary").get<std::vector<uint32_t>>();
    for (const auto& column : value.at("columns")) schema.columns.push_back({column.at("name"), static_cast<r::Type>(column.at("type").get<unsigned>()), column.value("nullable", false)});
    for (const auto& index : value.value("indexes", Json::array())) schema.indexes.push_back(Index(index));
    for (const auto& key : value.value("foreign_keys", Json::array()))
        schema.foreign_keys.push_back({key.at("name"), key.at("columns").get<std::vector<uint32_t>>(),
            key.value("referenced_table", uint64_t{0}), key.value("referenced_columns", std::vector<uint32_t>{})});
    return schema;
}
std::vector<uint32_t> All(const r::Schema& schema) { std::vector<uint32_t> out; for (size_t n = 0; n < schema.columns.size(); ++n) out.push_back(n); return out; }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const int wire_fd = dup(STDOUT_FILENO); if (wire_fd < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) return 2;
    FILE* wire = fdopen(wire_fd, "w"); if (!wire) return 2;
    axiom::Options options; options.memory_budget_bytes = 8u << 20; options.memtable_shards = 2;
    options.adaptive_memtable_shards = false; options.memtable_bytes = 256u << 10;
    options.flush_threads = 2; options.compaction_threads = 2; options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    std::unique_ptr<r::Database> db; std::map<std::string, std::unique_ptr<r::Transaction>> transactions;
    try { Ok(r::Database::Open(options, argv[1], &db)); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    for (std::string line; std::getline(std::cin, line);) {
        Json output; axiom::Status status;
        try {
            const auto command = Json::parse(line); const std::string op = command.at("op");
            const auto txn = command.value("txn", std::string("default"));
            if (op == "create") { r::TableId id; status = db->CreateTable(Schema(command.at("schema")), &id); if (status.ok()) output["id"] = id; }
            else if (op == "begin") {
                if (transactions.count(txn)) throw std::invalid_argument("transaction already exists");
                axiom::WriteOptions writes; writes.sync = true; axiom::TransactionOptions modes;
                modes.serializable = command.value("serializable", false);
                if (command.value("pessimistic", false)) modes.mode = axiom::TransactionOptions::Mode::kPessimistic;
                std::unique_ptr<r::Transaction> tx; status = db->BeginTransaction(writes, modes, &tx); if (status.ok()) transactions.emplace(txn, std::move(tx));
            } else if (op == "commit" || op == "rollback" || op == "savepoint" || op == "rollback_savepoint") {
                auto& tx = transactions.at(txn);
                if (op == "commit") { status = tx->Commit(); if (status.ok()) transactions.erase(txn); }
                else if (op == "rollback") { status = tx->Rollback(); transactions.erase(txn); }
                else status = op == "savepoint" ? tx->SetSavePoint() : tx->RollbackToSavePoint();
            } else if (op == "reopen") {
                transactions.clear(); status = db->Close(); if (status.ok()) { db.reset(); status = r::Database::Open(options, argv[1], &db); }
            } else if (op == "flush") status = db->Flush();
            else {
                r::TableId table; status = db->FindTable(command.at("table"), &table); r::Schema schema;
                if (status.ok()) status = db->DescribeTable(table, &schema);
                if (status.ok()) {
                    const auto all = All(schema);
                    if (op == "create_index" || op == "begin_index") status = op == "create_index" ? db->CreateIndex(table, Index(command.at("index"))) : db->BeginIndex(table, Index(command.at("index")));
                    else if (op == "resume_index") status = db->ResumeIndex(table, command.at("index"));
                    else if (op == "drop_index") status = db->DropIndex(table, command.at("index"));
                    else if (op == "drop_table") status = db->DropTable(table);
                    else {
                        auto& tx = transactions.at(txn);
                        if (op == "insert" || op == "upsert") { auto row = Row(command.at("row"), schema, all); status = op == "insert" ? tx->Insert(table, row) : tx->Upsert(table, row); }
                        else if (op == "update") status = tx->Update(table, Row(command.at("key"), schema, schema.primary_key), Row(command.at("row"), schema, all));
                        else if (op == "delete") status = tx->Delete(table, Row(command.at("key"), schema, schema.primary_key));
                        else if (op == "get" || op == "get_for_update") {
                            r::Row row; const auto key = Row(command.at("key"), schema, schema.primary_key);
                            status = op == "get" ? tx->Get(table, key, &row) : tx->GetForUpdate(table, key, &row);
                            if (status.ok()) output["row"] = Output(row, schema, all);
                        } else if (op == "scan") {
                            const auto index_name = command.value("index", std::string{}); auto columns = schema.primary_key;
                            if (!index_name.empty()) {
                                const auto it = std::find_if(schema.indexes.begin(), schema.indexes.end(), [&](const auto& index) { return index.name == index_name; });
                                if (it == schema.indexes.end()) throw std::invalid_argument("unknown index");
                                columns = it->columns;
                            }
                            r::ScanOptions scan; scan.reverse = command.value("reverse", false);
                            scan.lower_inclusive = command.value("lower_inclusive", true); scan.upper_inclusive = command.value("upper_inclusive", false);
                            if (command.contains("lower")) scan.lower = Row(command.at("lower"), schema, columns);
                            if (command.contains("upper")) scan.upper = Row(command.at("upper"), schema, columns);
                            scan.projection = command.value("projection", std::vector<uint32_t>{});
                            std::unique_ptr<r::Cursor> cursor; status = index_name.empty() ? tx->Scan(table, scan, &cursor) : tx->ScanIndex(table, index_name, scan, &cursor);
                            if (status.ok()) {
                                output["index_only"] = cursor->index_only(); output["rows"] = Json::array();
                                while (cursor->Valid()) { output["rows"].push_back(Output(cursor->row(), schema, scan.projection.empty() ? all : scan.projection)); cursor->Next(); }
                                status = cursor->status();
                            }
                        } else throw std::invalid_argument("unknown operation");
                    }
                }
            }
        } catch (const std::exception& e) { status = axiom::Status::InvalidArgument(e.what()); }
        output["ok"] = status.ok(); output["code"] = static_cast<unsigned>(status.code()); output["status"] = status.ToString();
        const auto bytes = output.dump() + "\n"; if (fwrite(bytes.data(), 1, bytes.size(), wire) != bytes.size() || fflush(wire)) return 1;
    }
    transactions.clear(); const auto status = db->Close(); fclose(wire); return status.ok() ? 0 : 1;
}
