#pragma once
#include "relational_model.h"
#include <set>
#include "read_stage_timing.h"

namespace relational_workload {
inline constexpr const char* kPointReadExecution = "independent-point-and-update-batches-v2";
// The caller owns one transaction per attempt. Returning a non-OK Status never
// commits partial work. Reads use the transaction snapshot in both adapters.
template<class Transaction> class Operations {
public:
    Operations(Transaction& transaction, const Shape& shape) : txn_(transaction), shape_(shape) {}
    uint64_t read_records = 0, written_records = 0, scanned_records = 0;
    axiom::Status NewOrderTxn(uint64_t warehouse, uint64_t district, uint64_t customer, uint64_t* order_id) {
        Row district_row;
        auto status = Read(Key(District, {warehouse, district}), 2, &district_row, true);
        if (!status.ok()) return status;
        const uint64_t order = district_row[0];
        if (!order || order == UINT64_MAX) return axiom::Status::InvalidArgument("order ids exhausted");
        ++district_row[0];
        status = Put(Key(District, {warehouse, district}), district_row); if (!status.ok()) return status;
        Row customer_row; status = Read(Key(Customer, {warehouse, district, customer}), 3, &customer_row);
        if (!status.ok()) return status;
        std::vector<std::string> item_keys, stock_keys;
        for (uint64_t line = 1; line <= shape_.lines; ++line) {
            const auto item = shape_.ItemForLine(order, line);
            item_keys.push_back(Key(Item, {item}));
            stock_keys.push_back(Key(Stock, {warehouse, item}));
        }
        // ItemForLine assigns consecutive item ordinals modulo items. Shape
        // requires items >= lines, so these stock keys are distinct even at
        // wraparound; no line can depend on another line's private stock write.
        std::vector<Row> items, stocks;
        status = ReadMany(item_keys, 1, &items); if (!status.ok()) return status;
        status = ReadMany(stock_keys, 3, &stocks, true); if (!status.ok()) return status;
        for (uint64_t line = 1; line <= shape_.lines; ++line) {
            const auto item = shape_.ItemForLine(order, line);
            const auto& item_row = items[line - 1];
            auto& stock = stocks[line - 1];
            // TPC-C-style stock cycling and integer-cent order amounts.
            stock[0] = stock[0] >= Shape::OrderQuantity + 10 ? stock[0] - Shape::OrderQuantity
                                                          : stock[0] + 91 - Shape::OrderQuantity;
            stock[1] += Shape::OrderQuantity; ++stock[2];
            status = Put(stock_keys[line - 1], stock); if (!status.ok()) return status;
            status = Put(Key(OrderLine, {warehouse, district, order, line}),
                         {item, Shape::OrderQuantity, item_row[0] * Shape::OrderQuantity, 0, 0});
            if (!status.ok()) return status;
        }
        status = Put(Key(Order, {warehouse, district, order}), {customer, 0, shape_.lines});
        if (status.ok()) status = Empty(OrderIndex(warehouse, district, customer, order));
        if (status.ok()) status = Empty(Key(NewOrder, {warehouse, district, order}));
        if (status.ok()) *order_id = order;
        return status;
    }
    axiom::Status PaymentTxn(uint64_t warehouse, uint64_t district, uint64_t customer, uint64_t cents, uint64_t history_id) {
        if (!cents) return axiom::Status::InvalidArgument("payment amount must be positive");
        const std::vector<std::string> keys{Key(Warehouse, {warehouse}),
            Key(District, {warehouse, district}), Key(Customer, {warehouse, district, customer})};
        const std::vector<size_t> fields{1, 2, 3}; // Row schemas, not an I/O capacity.
        std::vector<Row> rows;
        auto status = ReadManyWithFields(keys, [&](size_t i) { return fields[i]; }, &rows, true);
        if (!status.ok()) return status;
        auto& warehouse_row = rows[0]; auto& district_row = rows[1]; auto& customer_row = rows[2];
        warehouse_row[0] += cents; district_row[1] += cents;
        customer_row[0] -= cents; ++customer_row[1]; // Signed balance, encoded modulo 2^64.
        status = Put(Key(Warehouse, {warehouse}), warehouse_row);
        if (status.ok()) status = Put(Key(District, {warehouse, district}), district_row);
        if (status.ok()) status = Put(Key(Customer, {warehouse, district, customer}), customer_row);
        // Disjoint transaction ordinals supply stable history IDs; retries of
        // an uncommitted attempt do not manufacture another logical payment.
        if (status.ok()) status = Put(Key(History, {history_id}), {warehouse, district, customer, cents});
        return status;
    }
    axiom::Status OrderStatusTxn(uint64_t warehouse, uint64_t district, uint64_t customer,
                                uint64_t* order_id, uint64_t* cents) {
        *order_id = 0; *cents = 0;
        Row customer_row; auto status = Read(Key(Customer, {warehouse, district, customer}), 3, &customer_row);
        if (!status.ok()) return status;
        const auto prefix = OrderIndexPrefix(warehouse, district, customer);
        auto cursor = Iterator(prefix); cursor->SeekToLast();
        if (!cursor->Valid()) return cursor->status();
        const auto primary = DecodePrimary(cursor->key(), prefix.size());
        if (primary.size() != 1) return axiom::Status::Corruption("invalid order index primary key");
        ++scanned_records; *order_id = primary[0]; cursor.reset();
        Row order; status = Read(Key(Order, {warehouse, district, *order_id}), 3, &order);
        if (!status.ok()) return status;
        if (order[0] != customer) return axiom::Status::Corruption("order index customer mismatch");
        std::vector<std::string> line_keys;
        for (uint64_t line = 1; line <= order[2]; ++line)
            line_keys.push_back(Key(OrderLine, {warehouse, district, *order_id, line}));
        std::vector<Row> lines;
        status = ReadMany(line_keys, 5, &lines); if (!status.ok()) return status;
        for (const auto& row : lines) *cents += row[2];
        return {};
    }
    axiom::Status DeliveryTxn(uint64_t warehouse, uint64_t district, uint64_t carrier, uint64_t* order_id, uint64_t* cents) {
        *order_id = 0; *cents = 0;
        if (!carrier) return axiom::Status::InvalidArgument("delivery carrier must be nonzero");
        // Every new-order insertion advances this district key. Tracking it
        // protects the queue predicate against a concurrent insertion; tracking
        // the selected queue/order rows excludes competing deliveries.
        Row district_row;
        auto status = Read(Key(District, {warehouse, district}), 2, &district_row, true);
        if (!status.ok()) return status;
        const auto prefix = Prefix(NewOrder, {warehouse, district});
        auto cursor = Iterator(prefix); cursor->SeekToFirst();
        if (!cursor->Valid()) return cursor->status();
        const auto key = cursor->key().ToString();
        const auto primary = DecodePrimary(key, axiom::encoding::TablePrefix(NewOrder).size());
        if (primary.size() != 3 || primary[0] != warehouse || primary[1] != district)
            return axiom::Status::Corruption("invalid new-order queue key");
        ++scanned_records; *order_id = primary[2]; cursor.reset();
        Row order;
        const auto order_key = Key(Order, {warehouse, district, *order_id});
        status = Read(order_key, 3, &order, true); if (!status.ok()) return status;
        if (order[1]) return axiom::Status::Corruption("delivered order remains in new-order queue");
        order[1] = carrier;
        status = Put(order_key, order); if (!status.ok()) return status;
        for (uint64_t line = 1; line <= order[2]; ++line) {
            Row row; const auto line_key = Key(OrderLine, {warehouse, district, *order_id, line});
            status = Read(line_key, 5, &row, true); if (!status.ok()) return status;
            *cents += row[2]; row[3] = 1; row[4] = carrier;
            status = Put(line_key, row); if (!status.ok()) return status;
        }
        const auto customer_key = Key(Customer, {warehouse, district, order[0]});
        Row customer; status = Read(customer_key, 3, &customer, true); if (!status.ok()) return status;
        customer[0] += *cents; ++customer[2];
        status = Put(customer_key, customer); if (!status.ok()) return status;
        ++written_records; return txn_.Delete(key);
    }
    axiom::Status StockLevelTxn(uint64_t warehouse, uint64_t district, uint64_t threshold, uint64_t* low_items) {
        AXIOM_READ_STAGE_GROUP(stock_stage, District, Caller);
        *low_items = 0;
        Row district_row; auto status = Read(Key(District, {warehouse, district}), 2, &district_row);
        if (!status.ok()) return status;
        AXIOM_READ_STAGE_GROUP_SWITCH(stock_stage, CallerSetup, Caller);
        const auto next = district_row[0];
        const auto begin = next > shape_.stock_window ? next - shape_.stock_window : 1;
        const auto lower = Prefix(OrderLine, {warehouse, district, begin});
        const auto upper = Prefix(OrderLine, {warehouse, district, next});
        axiom::ReadOptions options; options.iterate_lower_bound = lower; options.iterate_upper_bound = upper;
        AXIOM_READ_STAGE_GROUP_SWITCH(stock_stage, OrderLineScan, Caller);
        auto cursor = txn_.NewIterator(options); cursor->SeekToFirst();
        std::set<uint64_t> items;
        for (; cursor->Valid(); cursor->Next()) {
            const auto row = Decode(cursor->value());
            if (row.size() != 5) return axiom::Status::Corruption("invalid stock-level order line");
            items.insert(row[0]); ++scanned_records;
        }
        status = cursor->status(); cursor.reset(); if (!status.ok()) return status;
        AXIOM_READ_STAGE_GROUP_SWITCH(stock_stage, CallerSetup, Caller);
        std::vector<std::string> stock_keys; stock_keys.reserve(items.size());
        for (const auto item : items) stock_keys.push_back(Key(Stock, {warehouse, item}));
        std::vector<Row> stocks;
        AXIOM_READ_STAGE_GROUP_SWITCH(stock_stage, StockPoints, Caller);
        status = ReadMany(stock_keys, 3, &stocks); if (!status.ok()) return status;
        AXIOM_READ_STAGE_GROUP_SWITCH(stock_stage, CallerSetup, Caller);
        for (const auto& stock : stocks) if (stock[0] < threshold) ++*low_items;
        return {};
    }
private:
    axiom::Status ReadMany(const std::vector<std::string>& owned, size_t fields,
                           std::vector<Row>* rows, bool for_update = false) {
        return ReadManyWithFields(owned, [fields](size_t) { return fields; }, rows, for_update);
    }
    template<class FieldCount>
    axiom::Status ReadManyWithFields(const std::vector<std::string>& owned, FieldCount fields,
                                     std::vector<Row>* rows, bool for_update) {
        AXIOM_READ_STAGE_SCOPE(batch_stage, ApiSetup);
        std::vector<axiom::Slice> keys; keys.reserve(owned.size());
        for (const auto& key : owned) keys.emplace_back(key);
        std::vector<std::vector<uint8_t>> values(keys.size());
        std::vector<axiom::Status> statuses(keys.size());
        AXIOM_READ_STAGE_SWITCH(batch_stage, Caller);
        const auto status = for_update ?
            txn_.MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()) :
            txn_.MultiGet(keys.data(), keys.size(), values.data(), statuses.data());
        read_records += keys.size();
        if (!status.ok()) return status;
        AXIOM_READ_STAGE_SWITCH(batch_stage, ValueValidation);
        rows->clear(); rows->reserve(keys.size());
        for (size_t i = 0; i < keys.size(); ++i) {
            if (!statuses[i].ok()) return statuses[i];
            rows->push_back(Decode(values[i]));
            if (rows->back().size() != fields(i)) return axiom::Status::Corruption("relational row field count mismatch");
        }
        return {};
    }
    axiom::Status Read(const std::string& key, size_t fields, Row* row, bool for_update = false) {
        std::vector<uint8_t> bytes;
        const auto status = for_update ? txn_.GetForUpdate(key, &bytes) : txn_.Get(key, &bytes);
        ++read_records;
        if (!status.ok()) return status;
        *row = Decode(bytes);
        return row->size() == fields ? axiom::Status{} : axiom::Status::Corruption("relational row field count mismatch");
    }
    axiom::Status Put(const std::string& key, const Row& row) {
        const auto value = Encode(row, shape_.value_bytes); ++written_records; return txn_.Put(key, value);
    }
    axiom::Status Empty(const std::string& key) { ++written_records; return txn_.Put(key, ""); }
    std::unique_ptr<axiom::Iterator> Iterator(const std::string& prefix) {
        const auto upper = axiom::encoding::PrefixSuccessor(prefix);
        if (!upper) throw std::runtime_error("relational prefix has no upper bound");
        axiom::ReadOptions options; options.iterate_lower_bound = prefix; options.iterate_upper_bound = *upper;
        return txn_.NewIterator(options); // Both adapters copy the bounds.
    }
    Transaction& txn_;
    const Shape& shape_;
};
}
