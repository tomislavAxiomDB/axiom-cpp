#pragma once

#include "axiom/relational.h"
#include "../workloads/relational_model.h"
#include <array>
#include <cstring>
#include <set>

// The five business operations below follow relational_operations.h. This
// adapter uses typed rows and automatic indexes; it never writes index keys.
namespace relational_comparison {
namespace r = axiom::relational;
using relational_workload::Shape;
using relational_workload::Table;
using namespace relational_workload;
inline constexpr std::array<const char*, 10> names{
    "", "warehouses", "districts", "customers", "items", "stocks", "orders",
    "order_lines", "new_orders", "histories"};
inline constexpr std::array<unsigned, 10> primary_fields{0,1,2,3,1,2,3,4,3,1};
inline constexpr std::array<unsigned, 10> value_fields{0,1,2,3,1,3,3,5,0,4};
inline std::array<r::Schema, 10> Schemas() {
    const std::array<std::vector<const char*>, 10> columns{{{}, {"w", "ytd"},
        {"w", "d", "next_order", "ytd"}, {"w", "d", "c", "balance", "payments", "deliveries"},
        {"i", "price"}, {"w", "i", "quantity", "ytd", "orders"},
        {"w", "d", "o", "c", "carrier", "lines"},
        {"w", "d", "o", "l", "i", "quantity", "amount", "delivered", "carrier"},
        {"w", "d", "o"}, {"h", "w", "d", "c", "amount"}}};
    std::array<r::Schema, 10> result;
    for (size_t t = 1; t < result.size(); ++t) {
        auto& schema = result[t]; schema.name = names[t];
        for (const auto* name : columns[t]) schema.columns.push_back({name, r::Type::kUint64});
        for (uint32_t c = 0; c < primary_fields[t]; ++c) schema.primary_key.push_back(c);
        if (t != NewOrder) schema.columns.push_back({"padding", r::Type::kBytes});
    }
    result[Customer].columns[3].type = r::Type::kInt64;
    result[Order].indexes.push_back({"orders_by_customer", {0,1,3}, {}});
    return result;
}
inline uint64_t U(const r::Value& value) {
    if (const auto* integer = std::get_if<uint64_t>(&value)) return *integer;
    return static_cast<uint64_t>(std::get<int64_t>(value));
}
inline int64_t Signed(uint64_t value) { int64_t result; std::memcpy(&result, &value, sizeof(result)); return result; }
inline r::Row Numbers(std::initializer_list<uint64_t> values) {
    r::Row row; row.reserve(values.size()); for (auto value : values) row.emplace_back(value); return row;
}
inline r::Row Full(Table table, r::Row key, std::initializer_list<uint64_t> values, const Shape& shape) {
    for (auto value : values) key.emplace_back(value);
    if (table == Customer) key[3] = Signed(U(key[3]));
    if (table != NewOrder) key.emplace_back(std::string(shape.value_bytes - 1 - value_fields[table] * 8, '\0'));
    return key;
}
struct InitialRow { Table table; r::Row row; unsigned entries; };
inline InitialRow Initial(const Shape& shape, uint64_t ordinal) {
    if (ordinal >= shape.records) throw std::out_of_range("initial relational ordinal");
    if (ordinal < shape.items) return {Item, Full(Item, Numbers({ordinal + 1}), {Shape::Price(ordinal + 1)}, shape), 1};
    ordinal -= shape.items;
    const auto w = ordinal / shape.per_warehouse + 1; ordinal %= shape.per_warehouse;
    if (!ordinal) return {Warehouse, Full(Warehouse, Numbers({w}), {0}, shape), 1};
    if (ordinal <= shape.items) return {Stock, Full(Stock, Numbers({w, ordinal}), {Shape::InitialStock, 0, 0}, shape), 1};
    ordinal -= 1 + shape.items;
    const auto district = ordinal / shape.per_district + 1; ordinal %= shape.per_district;
    if (!ordinal) return {District, Full(District, Numbers({w, district}), {shape.initial_orders + 1, 0}, shape), 1};
    if (ordinal <= shape.customers) return {Customer, Full(Customer, Numbers({w, district, ordinal}), {0, 0, 0}, shape), 1};
    ordinal -= 1 + shape.customers;
    const auto order = ordinal / (shape.lines + 3) + 1; ordinal %= shape.lines + 3;
    if (!ordinal) return {Order, Full(Order, Numbers({w, district, order}), {shape.CustomerForOrder(order), 0, shape.lines}, shape), 2};
    if (ordinal == 1) return {Order, {}, 0}; // maintained automatically by Insert(Order)
    if (ordinal == 2) return {NewOrder, Numbers({w, district, order}), 1};
    const auto line = ordinal - 2, item = shape.ItemForLine(order, line);
    return {OrderLine, Full(OrderLine, Numbers({w, district, order, line}),
        {item, Shape::OrderQuantity, Shape::Price(item) * Shape::OrderQuantity, 0, 0}, shape), 1};
}
inline r::Row Primary(Table table, const r::Row& row) { return {row.begin(), row.begin() + primary_fields[table]}; }
inline r::ScanOptions Prefix(const r::Row& prefix, bool reverse = false) {
    r::ScanOptions result; result.lower = prefix; result.upper = prefix;
    result.upper_inclusive = true; result.reverse = reverse; return result;
}
struct Outcome { uint64_t order = 0, amount = 0; };
enum class Kind : unsigned { NewOrder, Payment, OrderStatus, Delivery, StockLevel };
inline constexpr std::array<const char*, 5> kind_names{"new-order","payment","order-status","delivery","stock-level"};
struct Request { Kind kind; uint64_t warehouse, district, customer, amount, identity; };
class Operations {
public:
    Operations(r::Transaction& tx, const std::array<r::TableId, 10>& tables, const Shape& shape)
        : tx_(tx), tables_(tables), shape_(shape) {}
    axiom::Status Execute(const Request& request, Outcome* result, uint64_t threshold) {
        const auto w = request.warehouse, d = request.district, c = request.customer;
        switch (request.kind) {
            case Kind::NewOrder: return New(w, d, c, result);
            case Kind::Payment: return Pay(w, d, c, request.amount, request.identity);
            case Kind::OrderStatus: return Status(w, d, c, result);
            case Kind::Delivery: return Deliver(w, d, request.identity, result);
            case Kind::StockLevel: return StockCount(w, d, threshold, result);
        }
        return axiom::Status::InvalidArgument("unknown business operation");
    }
private:
    axiom::Status Read(Table t, std::initializer_list<uint64_t> key, r::Row* row, bool update = false) {
        return update ? tx_.GetForUpdate(tables_[t], Numbers(key), row) : tx_.Get(tables_[t], Numbers(key), row);
    }
    axiom::Status Update(Table t, const r::Row& row) { return tx_.Update(tables_[t], Primary(t, row), row); }
    axiom::Status Insert(Table t, std::initializer_list<uint64_t> key, std::initializer_list<uint64_t> values) {
        return tx_.Insert(tables_[t], Full(t, Numbers(key), values, shape_));
    }
    axiom::Status Many(Table t, const std::vector<r::Row>& keys, std::vector<r::Row>* rows, bool update = false) {
        rows->resize(keys.size()); std::vector<axiom::Status> statuses(keys.size());
        const auto status = update ? tx_.MultiGetForUpdate(tables_[t], keys.data(), keys.size(), rows->data(), statuses.data()) :
            tx_.MultiGet(tables_[t], keys.data(), keys.size(), rows->data(), statuses.data());
        if (!status.ok()) return status;
        for (const auto& item : statuses) if (!item.ok()) return item;
        return {};
    }
#define REL_CHECK(expression) do { const auto checked_status = (expression); if (!checked_status.ok()) return checked_status; } while (false)
    axiom::Status New(uint64_t w, uint64_t d, uint64_t c, Outcome* out) {
        r::Row district, customer; REL_CHECK(Read(District, {w,d}, &district, true));
        const auto order = U(district[2]); if (!order || order == UINT64_MAX) return axiom::Status::InvalidArgument("order IDs exhausted");
        district[2] = order + 1; REL_CHECK(Update(District, district)); REL_CHECK(Read(Customer, {w,d,c}, &customer));
        std::vector<r::Row> item_keys, stock_keys, items, stocks;
        for (uint64_t l = 1; l <= shape_.lines; ++l) {
            const auto item = shape_.ItemForLine(order, l); item_keys.push_back(Numbers({item})); stock_keys.push_back(Numbers({w,item}));
        }
        REL_CHECK(Many(Item, item_keys, &items)); REL_CHECK(Many(Stock, stock_keys, &stocks, true));
        for (uint64_t l = 1; l <= shape_.lines; ++l) {
            auto& stock = stocks[l-1]; const auto quantity = U(stock[2]);
            stock[2] = quantity >= Shape::OrderQuantity + 10 ? quantity - Shape::OrderQuantity : quantity + 91 - Shape::OrderQuantity;
            stock[3] = U(stock[3]) + Shape::OrderQuantity; stock[4] = U(stock[4]) + 1; REL_CHECK(Update(Stock, stock));
            REL_CHECK(Insert(OrderLine, {w,d,order,l}, {U(item_keys[l-1][0]),Shape::OrderQuantity,U(items[l-1][1])*Shape::OrderQuantity,0,0}));
        }
        REL_CHECK(Insert(Order, {w,d,order}, {c,0,shape_.lines}));
        REL_CHECK(Insert(NewOrder, {w,d,order}, {})); out->order = order; return {};
    }
    axiom::Status Pay(uint64_t w, uint64_t d, uint64_t c, uint64_t amount, uint64_t identity) {
        if (!amount) return axiom::Status::InvalidArgument("payment must be positive");
        const r::TableId tables[] = {tables_[Warehouse], tables_[District], tables_[Customer]};
        const r::Row keys[] = {Numbers({w}),Numbers({w,d}),Numbers({w,d,c})}; r::Row rows[3]; axiom::Status statuses[3];
        REL_CHECK(tx_.MultiGetForUpdate(tables, keys, 3, rows, statuses));
        for (const auto& status : statuses) REL_CHECK(status);
        rows[0][1] = U(rows[0][1]) + amount; rows[1][3] = U(rows[1][3]) + amount;
        rows[2][3] = Signed(U(rows[2][3]) - amount); rows[2][4] = U(rows[2][4]) + 1;
        REL_CHECK(Update(Warehouse, rows[0])); REL_CHECK(Update(District, rows[1])); REL_CHECK(Update(Customer, rows[2]));
        return Insert(History, {identity}, {w,d,c,amount});
    }
    axiom::Status Status(uint64_t w, uint64_t d, uint64_t c, Outcome* out) {
        r::Row customer; REL_CHECK(Read(Customer, {w,d,c}, &customer));
        auto options = Prefix(Numbers({w,d,c}), true); options.projection = {2};
        std::unique_ptr<r::Cursor> cursor; REL_CHECK(tx_.ScanIndex(tables_[Order], "orders_by_customer", options, &cursor));
        if (!cursor->Valid()) return cursor->status();
        out->order = U(cursor->row()[0]); cursor.reset(); r::Row order;
        REL_CHECK(Read(Order, {w,d,out->order}, &order));
        if (U(order[3]) != c) return axiom::Status::Corruption("order customer mismatch");
        std::vector<r::Row> keys, lines;
        for (uint64_t l = 1; l <= U(order[5]); ++l) keys.push_back(Numbers({w,d,out->order,l}));
        REL_CHECK(Many(OrderLine, keys, &lines)); for (const auto& line : lines) out->amount += U(line[6]); return {};
    }
    axiom::Status Deliver(uint64_t w, uint64_t d, uint64_t carrier, Outcome* out) {
        if (!carrier) return axiom::Status::InvalidArgument("carrier must be positive");
        r::Row district; REL_CHECK(Read(District, {w,d}, &district, true));
        std::unique_ptr<r::Cursor> cursor; REL_CHECK(tx_.Scan(tables_[NewOrder], Prefix(Numbers({w,d})), &cursor));
        if (!cursor->Valid()) return cursor->status();
        const auto key = cursor->primary_key(); out->order = U(key[2]); cursor.reset(); r::Row order;
        REL_CHECK(Read(Order, {w,d,out->order}, &order, true));
        if (U(order[4])) return axiom::Status::Corruption("delivered order remains queued");
        order[4] = carrier; REL_CHECK(Update(Order, order));
        for (uint64_t l = 1; l <= U(order[5]); ++l) {
            r::Row line; REL_CHECK(Read(OrderLine, {w,d,out->order,l}, &line, true));
            out->amount += U(line[6]); line[7] = uint64_t{1}; line[8] = carrier; REL_CHECK(Update(OrderLine, line));
        }
        r::Row customer; REL_CHECK(Read(Customer, {w,d,U(order[3])}, &customer, true));
        customer[3] = Signed(U(customer[3]) + out->amount); customer[5] = U(customer[5]) + 1;
        REL_CHECK(Update(Customer, customer)); return tx_.Delete(tables_[NewOrder], key);
    }
    axiom::Status StockCount(uint64_t w, uint64_t d, uint64_t threshold, Outcome* out) {
        r::Row district; REL_CHECK(Read(District, {w,d}, &district)); const auto next = U(district[2]);
        r::ScanOptions options; options.lower = Numbers({w,d,next > shape_.stock_window ? next - shape_.stock_window : 1});
        options.upper = Numbers({w,d,next}); options.projection = {4};
        std::unique_ptr<r::Cursor> cursor; REL_CHECK(tx_.Scan(tables_[OrderLine], options, &cursor));
        std::set<uint64_t> items; while (cursor->Valid()) { items.insert(U(cursor->row()[0])); cursor->Next(); }
        REL_CHECK(cursor->status()); cursor.reset(); std::vector<r::Row> keys, stocks;
        for (const auto item : items) keys.push_back(Numbers({w,item}));
        REL_CHECK(Many(Stock, keys, &stocks)); for (const auto& stock : stocks) if (U(stock[2]) < threshold) ++out->amount;
        return {};
    }
#undef REL_CHECK
    r::Transaction& tx_;
    const std::array<r::TableId, 10>& tables_;
    const Shape& shape_;
};
} // namespace relational_comparison
