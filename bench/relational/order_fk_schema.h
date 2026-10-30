#pragma once
#include "order_model.h"

namespace relational_comparison {
inline std::string ColumnNames(const r::Schema& schema, const std::vector<uint32_t>& columns) {
    std::string result;
    for (const auto column : columns) { if (!result.empty()) result += ','; result += schema.columns.at(column).name; }
    return result;
}
inline std::vector<uint32_t> PhysicalIndexColumns(const r::Schema& schema, const r::Index& index) {
    auto columns = index.columns;
    for (const auto column : schema.primary_key)
        if (std::find(columns.begin(), columns.end(), column) == columns.end()) columns.push_back(column);
    return columns;
}
inline std::set<std::string> ForeignKeyCatalogRows(bool enabled) {
    std::set<std::string> result;
    if (!enabled) return result;
    const auto schemas = Schemas(true);
    for (size_t t = 1; t < schemas.size(); ++t) for (const auto& fk : schemas[t].foreign_keys) {
        const auto& parent = schemas[fk.referenced_table];
        result.insert(fk.name + ":" + schemas[t].name + ":" + ColumnNames(schemas[t], fk.columns) +
            ":" + parent.name + ":" + ColumnNames(parent, fk.referenced_columns));
    }
    return result;
}
inline std::set<std::string> IndexCatalogRows(bool foreign_keys) {
    std::set<std::string> result;
    for (const auto& schema : Schemas(foreign_keys)) for (const auto& index : schema.indexes)
        result.insert(index.name + ":" + schema.name + ":" + ColumnNames(schema, PhysicalIndexColumns(schema, index)));
    return result;
}
// The index-only comparator uses the same physical indexes, with no claim of
// FK enforcement. Existing enforced-FK callers retain the full DDL by default.
inline std::vector<std::string> ForeignKeyDdl(bool enforce_constraints = true) {
    std::vector<std::string> result; const auto schemas = Schemas(true);
    for (size_t t = 1; t < schemas.size(); ++t) {
        const auto& schema = schemas[t];
        if (t != Order) for (const auto& index : schema.indexes)
            result.push_back("CREATE INDEX " + index.name + " ON " + schema.name + "(" +
                             ColumnNames(schema, PhysicalIndexColumns(schema, index)) + ")");
    }
    if (!enforce_constraints) return result;
    for (size_t t = 1; t < schemas.size(); ++t) for (const auto& fk : schemas[t].foreign_keys) {
        const auto& parent = schemas[fk.referenced_table];
        result.push_back("ALTER TABLE " + schemas[t].name + " ADD CONSTRAINT " + fk.name +
            " FOREIGN KEY(" + ColumnNames(schemas[t], fk.columns) + ") REFERENCES " + parent.name +
            "(" + ColumnNames(parent, fk.referenced_columns) + ") ON UPDATE RESTRICT ON DELETE RESTRICT");
    }
    return result;
}
// Keep the accepted SQL files byte-for-byte unchanged. In the explicit FK
// variant, move the existing parent INSERT before its children, exactly once.
inline void ParentFirstNewOrder(std::string* sql, bool postgres) {
    const std::string parent = postgres ?
        "    INSERT INTO orders VALUES(p_w,p_d,next_id,p_c,0,s.lines,decode(repeat('00',(s.value_bytes-25)::integer),'hex'));\n" :
        "    INSERT INTO orders VALUES(p_w,p_d,next_id,p_c,0,n_lines,UNHEX(REPEAT('00',bytes-25)));\n";
    const std::string before = postgres ? "    FOR line IN\n" : "    SET seen=0;\n";
    const auto at = sql->find(parent);
    if (at == std::string::npos || sql->find(parent, at + parent.size()) != std::string::npos)
        throw std::runtime_error("FK NewOrder parent statement drift");
    sql->erase(at, parent.size());
    const auto position = sql->find(before);
    if (position == std::string::npos || sql->find(before, position + before.size()) != std::string::npos)
        throw std::runtime_error("FK NewOrder insertion point drift");
    sql->insert(position, parent);
}
} // namespace relational_comparison
