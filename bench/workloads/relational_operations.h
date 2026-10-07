#pragma once
#include "relational_model.h"
#include <set>

namespace relational_workload {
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
        for (uint64_t line = 1; line <= shape_.lines; ++line) {
            const auto item = shape_.ItemForLine(order, line);
            Row item_row, stock;
            status = Read(Key(Item, {item}), 1, &item_row); if (!status.ok()) return status;
            const auto stock_key = Key(Stock, {warehouse, item});
            status = Read(stock_key, 3, &stock, true); if (!status.ok()) return status;
            // TPC-C-style stock cycling and integer-cent order amounts.
            stock[0] = stock[0] >= Shape::OrderQuantity + 10 ? stock[0] - Shape::OrderQuantity
                                                          : stock[0] + 91 - Shape::OrderQuantity;
            stock[1] += Shape::OrderQuantity; ++stock[2];
            status = Put(stock_key, stock); if (!status.ok()) return status;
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
        Row warehouse_row, district_row, customer_row;
        auto status = Read(Key(Warehouse, {warehouse}), 1, &warehouse_row, true); if (!status.ok()) return status;
        status = Read(Key(District, {warehouse, district}), 2, &district_row, true); if (!status.ok()) return status;
        status = Read(Key(Customer, {warehouse, district, customer}), 3, &customer_row, true); if (!status.ok()) return status;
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
        for (uint64_t line = 1; line <= order[2]; ++line) {
            Row row; status = Read(Key(OrderLine, {warehouse, district, *order_id, line}), 5, &row);
            if (!status.ok()) return status;
            *cents += row[2];
        }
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
        *low_items = 0;
        Row district_row; auto status = Read(Key(District, {warehouse, district}), 2, &district_row);
        if (!status.ok()) return status;
        const auto next = district_row[0];
        const auto begin = next > shape_.stock_window ? next - shape_.stock_window : 1;
        const auto lower = Prefix(OrderLine, {warehouse, district, begin});
        const auto upper = Prefix(OrderLine, {warehouse, district, next});
        axiom::ReadOptions options; options.iterate_lower_bound = lower; options.iterate_upper_bound = upper;
        auto cursor = txn_.NewIterator(options); cursor->SeekToFirst();
        std::set<uint64_t> items;
        for (; cursor->Valid(); cursor->Next()) {
            const auto row = Decode(cursor->value());
            if (row.size() != 5) return axiom::Status::Corruption("invalid stock-level order line");
            items.insert(row[0]); ++scanned_records;
        }
        status = cursor->status(); cursor.reset(); if (!status.ok()) return status;
        for (const auto item : items) {
            Row stock; status = Read(Key(Stock, {warehouse, item}), 3, &stock);
            if (!status.ok()) return status;
            if (stock[0] < threshold) ++*low_items;
        }
        return {};
    }
private:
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
