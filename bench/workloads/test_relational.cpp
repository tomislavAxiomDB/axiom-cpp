#include "semantic_engine.h"
#include "relational_operations.h"
#include <array>
#include <map>
#include <unistd.h>

namespace {
namespace rel = relational_workload;
using Model = std::map<std::string, std::string>;
void Set(Model& model, const rel::Shape& shape, rel::Table table, std::initializer_list<uint64_t> key, const rel::Row& row) {
    model[rel::Key(table, key)] = rel::Encode(row, shape.value_bytes);
}
Model Initial(const rel::Shape& shape) {
    // Independent nested-table construction checks the ordinal loader's
    // population partition, table/index namespaces and physical key count.
    Model model;
    for (uint64_t item = 1; item <= shape.items; ++item) Set(model, shape, rel::Item, {item}, {rel::Shape::Price(item)});
    for (uint64_t warehouse = 1; warehouse <= shape.warehouses; ++warehouse) {
        Set(model, shape, rel::Warehouse, {warehouse}, {0});
        for (uint64_t item = 1; item <= shape.items; ++item) Set(model, shape, rel::Stock, {warehouse, item}, {100, 0, 0});
        for (uint64_t district = 1; district <= shape.districts; ++district) {
            Set(model, shape, rel::District, {warehouse, district}, {shape.initial_orders + 1, 0});
            for (uint64_t customer = 1; customer <= shape.customers; ++customer)
                Set(model, shape, rel::Customer, {warehouse, district, customer}, {0, 0, 0});
            for (uint64_t order = 1; order <= shape.initial_orders; ++order) {
                const auto customer = 1 + (order - 1) % shape.customers;
                Set(model, shape, rel::Order, {warehouse, district, order}, {customer, 0, shape.lines});
                model[rel::OrderIndex(warehouse, district, customer, order)] = "";
                model[rel::Key(rel::NewOrder, {warehouse, district, order})] = "";
                for (uint64_t line = 1; line <= shape.lines; ++line) {
                    const auto item = 1 + ((order - 1) * shape.lines + line - 1) % shape.items;
                    Set(model, shape, rel::OrderLine, {warehouse, district, order, line},
                        {item, 5, rel::Shape::Price(item) * 5, 0, 0});
                }
            }
        }
    }
    return model;
}
void CheckModel(SemanticEngine& db, const Model& model) {
    std::vector<uint8_t> value;
    auto cursor = db.NewIterator(); cursor->SeekToFirst();
    for (const auto& [key, expected] : model) {
        Check(db.Get(key, &value)); Require(std::string(value.begin(), value.end()) == expected, "relational point/model mismatch");
        Require(cursor->Valid() && cursor->key().ToString() == key && cursor->value().ToString() == expected,
                "relational scan/model mismatch"); cursor->Next();
    }
    Require(!cursor->Valid(), "unexpected relational row or index"); Check(cursor->status());
    cursor->SeekToLast();
    for (auto row = model.rbegin(); row != model.rend(); ++row) {
        Require(cursor->Valid() && cursor->key().ToString() == row->first && cursor->value().ToString() == row->second,
                "relational reverse/model mismatch"); cursor->Prev();
    }
    Require(!cursor->Valid(), "unexpected reverse relational row"); Check(cursor->status());
}
void ModelNewOrder(Model& model, const rel::Shape& shape, uint64_t order, uint64_t customer) {
    auto district = rel::Decode(model.at(rel::Key(rel::District, {1, 1})));
    district[0] = order + 1; Set(model, shape, rel::District, {1, 1}, district);
    Set(model, shape, rel::Order, {1, 1, order}, {customer, 0, shape.lines});
    model[rel::OrderIndex(1, 1, customer, order)] = "";
    model[rel::Key(rel::NewOrder, {1, 1, order})] = "";
    for (uint64_t line = 1; line <= shape.lines; ++line) {
        const auto item = 1 + ((order - 1) * shape.lines + line - 1) % shape.items;
        auto stock = rel::Decode(model.at(rel::Key(rel::Stock, {1, item})));
        stock[0] -= 5; stock[1] += 5; ++stock[2]; // Fixture does not reach stock cycling.
        Set(model, shape, rel::Stock, {1, item}, stock);
        Set(model, shape, rel::OrderLine, {1, 1, order, line}, {item, 5, rel::Shape::Price(item) * 5, 0, 0});
    }
}
void ModelDelivery(Model& model, const rel::Shape& shape, uint64_t order, uint64_t carrier, uint64_t expected_amount) {
    auto record = rel::Decode(model.at(rel::Key(rel::Order, {1, 1, order})));
    record[1] = carrier; Set(model, shape, rel::Order, {1, 1, order}, record);
    auto customer = rel::Decode(model.at(rel::Key(rel::Customer, {1, 1, record[0]})));
    customer[0] += expected_amount; ++customer[2]; Set(model, shape, rel::Customer, {1, 1, record[0]}, customer);
    model.erase(rel::Key(rel::NewOrder, {1, 1, order}));
    for (uint64_t line = 1; line <= shape.lines; ++line) {
        auto value = rel::Decode(model.at(rel::Key(rel::OrderLine, {1, 1, order, line})));
        value[3] = 1; value[4] = carrier; Set(model, shape, rel::OrderLine, {1, 1, order, line}, value);
    }
}
void Cases(SemanticEngine& db, const rel::Shape& shape, Model& model) {
    auto old = db.BeginTransaction();
    auto transaction = db.BeginTransaction(); rel::Operations operations(*transaction, shape);
    uint64_t order = 0, amount = 0;
    Check(operations.NewOrderTxn(1, 1, 2, &order)); Require(order == 4, "incorrect new-order sequence");
    Check(transaction->Commit()); transaction.reset(); ModelNewOrder(model, shape, 4, 2); CheckModel(db, model);
    rel::Operations old_operations(*old, shape);
    Check(old_operations.OrderStatusTxn(1, 1, 2, &order, &amount));
    Require(order == 2 && amount == 1035, "order-status did not retain its snapshot"); Check(old->Rollback()); old.reset();
    transaction = db.BeginTransaction();
    Check(rel::Operations(*transaction, shape).PaymentTxn(1, 1, 2, 123, 77)); Check(transaction->Commit()); transaction.reset();
    Set(model, shape, rel::Warehouse, {1}, {123}); Set(model, shape, rel::District, {1, 1}, {5, 123});
    Set(model, shape, rel::Customer, {1, 1, 2}, {uint64_t{0} - 123, 1, 0});
    Set(model, shape, rel::History, {77}, {1, 1, 2, 123}); CheckModel(db, model);
    transaction = db.BeginTransaction();
    Check(rel::Operations(*transaction, shape).OrderStatusTxn(1, 1, 2, &order, &amount));
    Require(order == 4 && amount == 1040, "order-status index returned the wrong latest order");
    Check(rel::Operations(*transaction, shape).StockLevelTxn(1, 1, 96, &amount));
    Require(amount == 2, "stock-level did not count distinct low-stock items"); Check(transaction->Commit()); transaction.reset();
    for (uint64_t carrier : {9u, 10u}) {
        transaction = db.BeginTransaction();
        Check(rel::Operations(*transaction, shape).DeliveryTxn(1, 1, carrier, &order, &amount));
        Require(order == carrier - 8 && amount == (carrier == 9 ? 1015u : 1035u), "delivery queue ordering/amount mismatch");
        Check(transaction->Commit()); transaction.reset(); ModelDelivery(model, shape, order, carrier, amount);
        CheckModel(db, model);
    }
    transaction = db.BeginTransaction();
    Require(rel::Operations(*transaction, shape).NewOrderTxn(1, 1, 999, &order).IsNotFound(), "invalid customer accepted");
    Check(transaction->Rollback()); transaction.reset(); CheckModel(db, model);
    auto first = db.BeginTransaction(), second = db.BeginTransaction();
    Check(rel::Operations(*first, shape).NewOrderTxn(1, 1, 1, &order));
    Check(rel::Operations(*second, shape).NewOrderTxn(1, 1, 3, &order));
    Check(first->Commit()); first.reset(); Require(second->Commit().IsBusy(), "conflicting order allocator committed twice");
    Check(second->Rollback()); second.reset(); ModelNewOrder(model, shape, 5, 1); CheckModel(db, model);
}
void UpdateReadAdapter(SemanticEngine& db, const Model& model) {
    // This read-only transaction must validate GetForUpdate dependencies even
    // when it writes neither the existing key nor the absent key.
    const auto existing = model.begin();
    const std::string absent = "adapter-absent";
    for (bool missing : {false, true}) {
        auto tx = db.BeginTransaction();
        const std::array<axiom::Slice, 3> keys{existing->first, absent, existing->first};
        std::array<std::vector<uint8_t>, 3> values; std::array<axiom::Status, 3> statuses;
        Check(tx->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()));
        Require(statuses[0].ok() && statuses[1].IsNotFound() && statuses[2].ok() &&
                values[0] == values[2] && values[1].empty(), "adapter update batch presence mismatch");
        Check(db.Put(missing ? absent : existing->first, missing ? "inserted" : existing->second));
        Require(tx->Commit().IsBusy(), "adapter update batch lost existing/absent validation");
        Check(tx->Rollback());
    }
    auto cleanup = db.BeginTransaction(); Check(cleanup->Delete(absent)); Check(cleanup->Commit());
    auto tx = db.BeginTransaction(); Check(tx->Put(existing->first, "")); Check(tx->Put(absent, "private"));
    const std::array<axiom::Slice, 4> keys{existing->first, absent, axiom::Slice(nullptr, 1), absent};
    std::array<std::vector<uint8_t>, 4> values; std::array<axiom::Status, 4> statuses;
    Check(tx->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].ok() && values[0].empty() && statuses[1].ok() &&
            std::string(values[1].begin(), values[1].end()) == "private" && values[1] == values[3] &&
            statuses[2].IsInvalidArgument() && values[2].empty(), "adapter update batch private/error isolation mismatch");
    Check(tx->Rollback()); CheckModel(db, model);
}
void RepeatedStockKeys(const std::string& root) {
    rel::Shape shape{1, 1, 1, 2, 1, 2, 1, 128}; shape.Validate();
    auto model = Initial(shape); const auto path = root + "/all-items";
    auto settings = SemanticEngine::BuildSettings(path, {}, false);
    SemanticEngine db(path, settings, true);
    for (const auto& [key, value] : model) Check(db.Put(key, value));
    // At items == lines, each order touches every stock key. The second order
    // in one transaction must see the first order's private batched updates.
    auto tx = db.BeginTransaction(); rel::Operations operations(*tx, shape); uint64_t order = 0;
    for (uint64_t expected : {2u, 3u}) {
        Check(operations.NewOrderTxn(1, 1, 1, &order)); Require(order == expected, "private district sequence mismatch");
        ModelNewOrder(model, shape, expected, 1);
    }
    Check(tx->Commit()); tx.reset(); CheckModel(db, model); db.Flush(); db.Close();
}
}

int main() {
    char pattern[] = "/tmp/axiom-relational-XXXXXX";
    const char* root = mkdtemp(pattern); if (!root) return 1;
    try {
        rel::Shape shape{2, 2, 3, 7, 3, 2, 2, 128}; shape.Validate();
        Require(shape.records == 99, "initial table/index population is incorrect");
        auto model = Initial(shape); Require(model.size() == shape.records, "initial model duplicate key");
        const auto path = std::string(root) + "/db";
        auto settings = SemanticEngine::BuildSettings(path, {}, false);
        {
            SemanticEngine db(path, settings, true);
            for (uint64_t ordinal = 0; ordinal < shape.records; ++ordinal) {
                const auto [key, value] = shape.Initial(ordinal); Check(db.Put(key, value));
            }
            CheckModel(db, model); UpdateReadAdapter(db, model); Cases(db, shape, model);
            db.Flush(); CheckModel(db, model); db.Close();
        }
        SemanticEngine::RequireExisting(settings);
        {
            SemanticEngine db(path, settings, true); CheckModel(db, model); db.Close();
        }
        RepeatedStockKeys(root);
        std::filesystem::remove_all(root);
        std::cout << "PASS table/index model, five transaction types, snapshot, rollback, conflicts and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
