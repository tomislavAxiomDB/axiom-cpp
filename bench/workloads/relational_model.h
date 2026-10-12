#pragma once
#include "axiom/encoding.h"
#include <algorithm>
#include <initializer_list>
#include <stdexcept>
#include <vector>

namespace relational_workload {
enum Table : uint32_t { Warehouse = 1, District, Customer, Item, Stock, Order, OrderLine, NewOrder, History };
using Row = std::vector<uint64_t>;
inline axiom::encoding::Tuple Tuple(std::initializer_list<uint64_t> fields) {
    axiom::encoding::Tuple tuple; for (const auto field : fields) tuple.Unsigned(field); return tuple;
}
inline std::string Key(Table table, std::initializer_list<uint64_t> primary) {
    return axiom::encoding::TableRow(table, Tuple(primary));
}
inline std::string Prefix(Table table, std::initializer_list<uint64_t> primary) {
    return axiom::encoding::TablePrefix(table) + Tuple(primary).prefix();
}
inline std::string OrderIndexPrefix(uint64_t warehouse, uint64_t district, uint64_t customer) {
    return axiom::encoding::IndexValuePrefix(Order, 1, Tuple({warehouse, district, customer}));
}
inline std::string OrderIndex(uint64_t warehouse, uint64_t district, uint64_t customer, uint64_t order) {
    return axiom::encoding::IndexEntry(Order, 1, Tuple({warehouse, district, customer}), Tuple({order}));
}
inline std::vector<uint64_t> DecodePrimary(axiom::Slice key, size_t prefix_bytes) {
    if (key.size() < prefix_bytes) throw std::runtime_error("truncated relational key");
    std::vector<axiom::encoding::Field> fields;
    const auto status = axiom::encoding::DecodeTuple({key.data() + prefix_bytes, key.size() - prefix_bytes}, &fields);
    if (!status.ok()) throw std::runtime_error(status.ToString());
    std::vector<uint64_t> primary;
    for (const auto& field : fields) {
        if (!std::holds_alternative<uint64_t>(field)) throw std::runtime_error("incorrect relational key type");
        primary.push_back(std::get<uint64_t>(field));
    }
    return primary;
}
inline std::string Encode(const Row& fields, size_t value_bytes) {
    if (fields.size() > UINT8_MAX || fields.size() > (SIZE_MAX - 1) / 8 || value_bytes < 1 + fields.size() * 8)
        throw std::invalid_argument("row payload cannot hold its fields");
    std::string value(value_bytes, '\0'); value[0] = static_cast<char>(fields.size());
    for (size_t field = 0; field < fields.size(); ++field)
        for (size_t byte = 0; byte < 8; ++byte)
            value[1 + field * 8 + byte] = static_cast<char>(fields[field] >> (byte * 8));
    return value;
}
inline Row Decode(axiom::Slice bytes) {
    if (bytes.empty() || !bytes.valid()) throw std::runtime_error("empty relational row payload");
    const auto fields = static_cast<uint8_t>(bytes.data()[0]);
    if (bytes.size() < 1u + size_t{fields} * 8) throw std::runtime_error("truncated relational row payload");
    Row row(fields);
    for (size_t field = 0; field < fields; ++field)
        for (size_t byte = 0; byte < 8; ++byte)
            row[field] |= uint64_t{static_cast<uint8_t>(bytes.data()[1 + field * 8 + byte])} << (byte * 8);
    for (size_t at = 1 + size_t{fields} * 8; at < bytes.size(); ++at)
        if (bytes.data()[at] != 0) throw std::runtime_error("corrupt relational row padding");
    return row;
}
inline Row Decode(const std::vector<uint8_t>& bytes) { return Decode({bytes.data(), bytes.size()}); }
struct Shape {
    uint64_t warehouses, districts, customers, items, initial_orders, lines, stock_window;
    size_t value_bytes;
    uint64_t per_district = 0, per_warehouse = 0, records = 0;
    void Validate() {
        if (!warehouses || !districts || !customers || !items || !initial_orders || !lines ||
            items < lines || !stock_window || value_bytes < 1 + 5 * sizeof(uint64_t))
            throw std::invalid_argument("invalid relational dimensions");
        const __uint128_t district = 1 + __uint128_t{customers} + __uint128_t{initial_orders} * (3 + __uint128_t{lines});
        const __uint128_t warehouse = 1 + __uint128_t{items} + __uint128_t{districts} * district;
        const __uint128_t total = items + __uint128_t{warehouses} * warehouse;
        if (total > UINT64_MAX || initial_orders == UINT64_MAX) throw std::invalid_argument("relational dimensions overflow");
        per_district = static_cast<uint64_t>(district); per_warehouse = static_cast<uint64_t>(warehouse);
        records = static_cast<uint64_t>(total);
    }
    uint64_t CustomerForOrder(uint64_t order) const { return 1 + (order - 1) % customers; }
    uint64_t ItemForLine(uint64_t order, uint64_t line) const {
        return 1 + static_cast<uint64_t>((__uint128_t{order - 1} * lines + line - 1) % items);
    }
    // Deterministic integer cents and quantity; these are business data, not
    // allocator, batching or engine-resource controls.
    static uint64_t Price(uint64_t item) { return 100 + item % 10000; }
    static constexpr uint64_t InitialStock = 100, OrderQuantity = 5;
    std::pair<std::string, std::string> Initial(uint64_t ordinal) const {
        if (ordinal >= records) throw std::out_of_range("relational initial record");
        if (ordinal < items) return {Key(Item, {ordinal + 1}), Encode({Price(ordinal + 1)}, value_bytes)};
        ordinal -= items;
        const auto warehouse = ordinal / per_warehouse + 1; ordinal %= per_warehouse;
        if (!ordinal) return {Key(Warehouse, {warehouse}), Encode({0}, value_bytes)};
        if (ordinal <= items) return {Key(Stock, {warehouse, ordinal}), Encode({InitialStock, 0, 0}, value_bytes)};
        ordinal -= 1 + items;
        const auto district = ordinal / per_district + 1; ordinal %= per_district;
        if (!ordinal) return {Key(District, {warehouse, district}), Encode({initial_orders + 1, 0}, value_bytes)};
        if (ordinal <= customers) return {Key(Customer, {warehouse, district, ordinal}), Encode({0, 0, 0}, value_bytes)};
        ordinal -= 1 + customers;
        const auto order = ordinal / (lines + 3) + 1; ordinal %= lines + 3;
        const auto customer = CustomerForOrder(order);
        if (ordinal == 0) return {Key(Order, {warehouse, district, order}), Encode({customer, 0, lines}, value_bytes)};
        if (ordinal == 1) return {OrderIndex(warehouse, district, customer, order), ""};
        if (ordinal == 2) return {Key(NewOrder, {warehouse, district, order}), ""};
        const auto line = ordinal - 2, item = ItemForLine(order, line);
        return {Key(OrderLine, {warehouse, district, order, line}),
                Encode({item, OrderQuantity, Price(item) * OrderQuantity, 0, 0}, value_bytes)};
    }
};
}
