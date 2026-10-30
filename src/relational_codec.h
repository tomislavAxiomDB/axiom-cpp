#pragma once
#include "axiom/relational.h"

namespace axiom::relational::detail {
Status ValidateSchema(const Schema& schema, bool persisted = false);
Status ValidateRow(const Schema& schema, const Row& row);
Status EncodeTuple(const Schema& schema, const std::vector<uint32_t>& columns,
                   const Row& fields, bool complete, std::string* output);
Status DecodeTuple(const Schema& schema, const std::vector<uint32_t>& columns,
                   Slice bytes, size_t* offset, Row* output);
Status EncodeRow(const Schema& schema, const std::vector<uint32_t>& columns,
                 const Row& values, std::string* output);
Status DecodeRow(const Schema& schema, const std::vector<uint32_t>& columns,
                 Slice bytes, Row* output);
std::vector<uint32_t> AllColumns(const Schema& schema);
Row Select(const Row& row, const std::vector<uint32_t>& columns);
bool HasNull(const Row& row);
// Compiled once per immutable table/index layout. Field ordinals refer to the
// full row, avoiding intermediate selected/copied rows during value encoding.
struct ValueLayout {
    struct Field {
        uint32_t ordinal;
        uint32_t null_bit;
        unsigned width;
        bool variable, tail;
    };
    std::vector<Field> fields;
    size_t nullable = 0, header = 0;
    void Compile(const Schema& schema, const std::vector<uint32_t>& columns);
};
Status EncodeValue(const Schema& schema, const ValueLayout& layout, const Row& row, std::string* output);
// Writes only the layout's columns into an already sized full row.
Status DecodeValue(const Schema& schema, const ValueLayout& layout, Slice bytes, Row* row);
std::string RowPrefix(TableId table, unsigned format = 1);
std::string IndexTablePrefix(TableId table, unsigned format = 1);
std::string ProgressTablePrefix(TableId table, unsigned format = 1);
std::string IndexPrefix(TableId table, uint64_t index, unsigned format = 1);
std::string ProgressKey(TableId table, uint64_t index, unsigned format = 1);
std::string CatalogKey();
void AppendNumber(std::string* output, uint64_t value, unsigned width);
bool ReadNumber(Slice input, size_t* offset, unsigned width, uint64_t* value);
} // namespace axiom::relational::detail
