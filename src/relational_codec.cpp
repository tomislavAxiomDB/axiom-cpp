#include "relational_codec.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>

namespace axiom::relational::detail {
namespace {
constexpr uint64_t kSign = uint64_t{1} << 63;
bool Utf8(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
        const auto first = static_cast<uint8_t>(text[at++]);
        if (!first) return false;
        if (first < 0x80) continue;
        unsigned extra; uint32_t value, minimum;
        if (first >= 0xc2 && first <= 0xdf) { extra = 1; value = first & 31; minimum = 0x80; }
        else if (first >= 0xe0 && first <= 0xef) { extra = 2; value = first & 15; minimum = 0x800; }
        else if (first >= 0xf0 && first <= 0xf4) { extra = 3; value = first & 7; minimum = 0x10000; }
        else return false;
        if (text.size() - at < extra) return false;
        for (unsigned n = 0; n < extra; ++n) {
            const auto byte = static_cast<uint8_t>(text[at++]);
            if ((byte & 0xc0) != 0x80) return false;
            value = (value << 6) | (byte & 63);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    }
    return true;
}
Status Validate(const Column& column, const Value& value) {
    if (std::holds_alternative<std::monostate>(value))
        return column.nullable ? Status::OK() : Status::InvalidArgument("NULL in non-null column: " + column.name);
    bool valid = false;
    switch (column.type) {
    case Type::kInt64: valid = std::holds_alternative<int64_t>(value); break;
    case Type::kUint64: valid = std::holds_alternative<uint64_t>(value); break;
    case Type::kDouble: valid = std::holds_alternative<double>(value) && std::isfinite(std::get<double>(value)); break;
    case Type::kBool: valid = std::holds_alternative<bool>(value); break;
    case Type::kText: valid = std::holds_alternative<std::string>(value) && Utf8(std::get<std::string>(value)); break;
    case Type::kBytes: valid = std::holds_alternative<std::string>(value); break;
    }
    return valid ? Status::OK() : Status::InvalidArgument("incorrect value type/representation: " + column.name);
}
Status Columns(const Schema& schema, const std::vector<uint32_t>& columns, bool nonempty) {
    if (nonempty && columns.empty()) return Status::InvalidArgument("empty key definition");
    std::set<uint32_t> unique;
    for (const auto ordinal : columns)
        if (ordinal >= schema.columns.size() || !unique.insert(ordinal).second)
            return Status::InvalidArgument("invalid or repeated column ordinal");
    return {};
}
uint64_t Number(Type type, const Value& value) {
    if (type == Type::kInt64) return static_cast<uint64_t>(std::get<int64_t>(value)) ^ kSign;
    if (type == Type::kUint64) return std::get<uint64_t>(value);
    if (type == Type::kBool) return std::get<bool>(value) ? 1 : 0;
    double d = std::get<double>(value); if (d == 0) d = 0;
    uint64_t bits; static_assert(sizeof(bits) == sizeof(d)); std::memcpy(&bits, &d, sizeof(bits));
    return bits & kSign ? ~bits : bits ^ kSign;
}
Status FromNumber(Type type, uint64_t bits, Value* result) {
    if (type == Type::kInt64) {
        *result = bits < kSign ? std::numeric_limits<int64_t>::min() + static_cast<int64_t>(bits)
                              : static_cast<int64_t>(bits - kSign);
    } else if (type == Type::kUint64) *result = bits;
    else if (type == Type::kBool) {
        if (bits > 1) return Status::Corruption("invalid relational boolean");
        *result = bits != 0;
    } else {
        bits = bits & kSign ? bits ^ kSign : ~bits;
        double d; std::memcpy(&d, &bits, sizeof(d));
        if (!std::isfinite(d) || (d == 0 && std::signbit(d))) return Status::Corruption("noncanonical relational float");
        *result = d;
    }
    return {};
}
bool StringType(Type type) { return type == Type::kText || type == Type::kBytes; }
}

void AppendNumber(std::string* output, uint64_t value, unsigned width) {
    for (unsigned remaining = width; remaining; --remaining)
        output->push_back(static_cast<char>(value >> ((remaining - 1) * 8)));
}
bool ReadNumber(Slice input, size_t* offset, unsigned width, uint64_t* value) {
    if (*offset > input.size() || input.size() - *offset < width) return false;
    *value = 0;
    for (unsigned n = 0; n < width; ++n) *value = (*value << 8) | static_cast<uint8_t>(input.data()[(*offset)++]);
    return true;
}
Status ValidateSchema(const Schema& schema, bool persisted) {
    if (schema.name.empty() || !Utf8(schema.name) || schema.columns.empty() || schema.columns.size() > UINT32_MAX)
        return Status::InvalidArgument("empty/oversized relational schema");
    std::set<std::string> names;
    for (const auto& column : schema.columns)
        if (column.name.empty() || !Utf8(column.name) || !names.insert(column.name).second || static_cast<unsigned>(column.type) > static_cast<unsigned>(Type::kBytes))
            return Status::InvalidArgument("invalid column definition");
    auto status = Columns(schema, schema.primary_key, true); if (!status.ok()) return status;
    for (auto column : schema.primary_key) if (schema.columns[column].nullable)
        return Status::InvalidArgument("primary-key columns must be non-null");
    names.clear(); std::set<uint64_t> ids;
    for (const auto& index : schema.indexes) {
        if (index.name.empty() || !Utf8(index.name) || !names.insert(index.name).second ||
            (persisted ? (!index.id || !ids.insert(index.id).second) : index.id != 0) ||
            static_cast<unsigned>(index.state) > static_cast<unsigned>(IndexState::kReady))
            return Status::InvalidArgument("invalid index definition");
        status = Columns(schema, index.columns, true); if (!status.ok()) return status;
        status = Columns(schema, index.include, false); if (!status.ok()) return status;
        for (auto column : index.include)
            if (std::find(index.columns.begin(), index.columns.end(), column) != index.columns.end() ||
                std::find(schema.primary_key.begin(), schema.primary_key.end(), column) != schema.primary_key.end())
                return Status::InvalidArgument("included column already belongs to index key");
    }
    names.clear();
    for (const auto& key : schema.foreign_keys) {
        if (key.name.empty() || !Utf8(key.name) || !names.insert(key.name).second ||
            (persisted && (!key.referenced_table || key.referenced_columns.empty())))
            return Status::InvalidArgument("invalid foreign-key definition");
        status = Columns(schema, key.columns, true); if (!status.ok()) return status;
        if (!key.referenced_columns.empty() && key.columns.size() != key.referenced_columns.size())
            return Status::InvalidArgument("foreign-key arity differs from parent");
    }
    return {};
}
Status ValidateRow(const Schema& schema, const Row& row) {
    if (row.size() != schema.columns.size()) return Status::InvalidArgument("row column count differs from schema");
    for (size_t n = 0; n < row.size(); ++n) { auto s = Validate(schema.columns[n], row[n]); if (!s.ok()) return s; }
    return {};
}
Status EncodeTuple(const Schema& schema, const std::vector<uint32_t>& columns,
                   const Row& fields, bool complete, std::string* output) {
    if (!output || fields.size() > columns.size() || (complete && fields.size() != columns.size()))
        return Status::InvalidArgument("key arity differs from schema");
    std::string encoded;
    for (size_t n = 0; n < fields.size(); ++n) {
        const auto& column = schema.columns.at(columns[n]); const auto& value = fields[n];
        auto status = Validate(column, value); if (!status.ok()) return status;
        if (std::holds_alternative<std::monostate>(value)) { encoded.push_back(1); continue; }
        encoded.push_back(2);
        if (StringType(column.type)) {
            for (const char byte : std::get<std::string>(value)) {
                encoded.push_back(byte); if (!byte) encoded.push_back(static_cast<char>(255));
            }
            encoded.append(2, '\0');
        } else AppendNumber(&encoded, Number(column.type, value), column.type == Type::kBool ? 1 : 8);
    }
    if (complete) encoded.push_back(0);
    *output = std::move(encoded); return {};
}
Status DecodeTuple(const Schema& schema, const std::vector<uint32_t>& columns,
                   Slice bytes, size_t* offset, Row* output) {
    if (!offset || !output || !bytes.valid() || *offset > bytes.size()) return Status::Corruption("invalid relational key");
    Row values; values.reserve(columns.size());
    for (const auto ordinal : columns) {
        const auto& column = schema.columns.at(ordinal);
        if (*offset == bytes.size()) return Status::Corruption("truncated relational key");
        auto tag = static_cast<uint8_t>(bytes.data()[(*offset)++]);
        if (tag == 1) {
            if (!column.nullable) return Status::Corruption("NULL in non-null key");
            values.emplace_back(); continue;
        }
        if (tag != 2) return Status::Corruption("invalid relational key tag");
        if (StringType(column.type)) {
            std::string value; bool ended = false;
            while (*offset < bytes.size()) {
                char byte = bytes.data()[(*offset)++];
                if (byte) { value.push_back(byte); continue; }
                if (*offset == bytes.size()) break;
                tag = static_cast<uint8_t>(bytes.data()[(*offset)++]);
                if (!tag) { ended = true; break; }
                if (tag != 255) return Status::Corruption("invalid relational key escape");
                value.push_back(0);
            }
            if (!ended || (column.type == Type::kText && !Utf8(value))) return Status::Corruption("malformed relational key string");
            values.emplace_back(std::move(value));
        } else {
            uint64_t bits; if (!ReadNumber(bytes, offset, column.type == Type::kBool ? 1 : 8, &bits)) return Status::Corruption("truncated relational key number");
            Value value; auto status = FromNumber(column.type, bits, &value); if (!status.ok()) return status;
            values.push_back(std::move(value));
        }
    }
    if (*offset == bytes.size() || bytes.data()[(*offset)++] != 0) return Status::Corruption("missing relational tuple terminator");
    *output = std::move(values); return {};
}
Status EncodeRow(const Schema& schema, const std::vector<uint32_t>& columns,
                 const Row& values, std::string* output) {
    if (!output || columns.size() != values.size()) return Status::InvalidArgument("invalid relational row encoder arguments");
    std::string bytes(1 + (columns.size() + 7) / 8, '\0'); bytes[0] = 1;
    for (size_t n = 0; n < columns.size(); ++n) {
        const auto& column = schema.columns.at(columns[n]); const auto& value = values[n];
        auto status = Validate(column, value); if (!status.ok()) return status;
        if (std::holds_alternative<std::monostate>(value)) { bytes[1 + n / 8] |= static_cast<char>(1u << (n % 8)); continue; }
        if (StringType(column.type)) {
            const auto& text = std::get<std::string>(value);
            if (text.size() > UINT32_MAX) return Status::InvalidArgument("relational field exceeds format limit");
            AppendNumber(&bytes, text.size(), 4); bytes.append(text);
        } else AppendNumber(&bytes, Number(column.type, value), column.type == Type::kBool ? 1 : 8);
    }
    if (bytes.size() > UINT32_MAX) return Status::InvalidArgument("relational row exceeds engine limit");
    *output = std::move(bytes); return {};
}
Status DecodeRow(const Schema& schema, const std::vector<uint32_t>& columns, Slice bytes, Row* output) {
    const size_t header = 1 + (columns.size() + 7) / 8;
    if (!output || !bytes.valid() || bytes.size() < header || bytes.data()[0] != 1)
        return Status::Corruption("invalid relational row header");
    if (columns.size() % 8 && (static_cast<uint8_t>(bytes.data()[header - 1]) >> (columns.size() % 8)))
        return Status::Corruption("nonzero reserved relational null bits");
    Row row; row.reserve(columns.size()); size_t at = header;
    for (size_t n = 0; n < columns.size(); ++n) {
        const auto& column = schema.columns.at(columns[n]);
        if (static_cast<uint8_t>(bytes.data()[1 + n / 8]) & (1u << (n % 8))) {
            if (!column.nullable) return Status::Corruption("NULL in persisted non-null column");
            row.emplace_back(); continue;
        }
        uint64_t bits;
        if (StringType(column.type)) {
            if (!ReadNumber(bytes, &at, 4, &bits) || bits > bytes.size() - at) return Status::Corruption("truncated relational field");
            std::string text(bytes.data() + at, static_cast<size_t>(bits)); at += bits;
            if (column.type == Type::kText && !Utf8(text)) return Status::Corruption("malformed relational text");
            row.emplace_back(std::move(text));
        } else {
            if (!ReadNumber(bytes, &at, column.type == Type::kBool ? 1 : 8, &bits)) return Status::Corruption("truncated relational number");
            Value value; auto status = FromNumber(column.type, bits, &value); if (!status.ok()) return status;
            row.push_back(std::move(value));
        }
    }
    if (at != bytes.size()) return Status::Corruption("trailing relational row data");
    *output = std::move(row); return {};
}
std::vector<uint32_t> AllColumns(const Schema& schema) {
    std::vector<uint32_t> columns; columns.reserve(schema.columns.size());
    for (size_t n = 0; n < schema.columns.size(); ++n) columns.push_back(static_cast<uint32_t>(n));
    return columns;
}
Row Select(const Row& row, const std::vector<uint32_t>& columns) {
    Row values; values.reserve(columns.size()); for (auto column : columns) values.push_back(row.at(column)); return values;
}
bool HasNull(const Row& row) { for (const auto& value : row) if (std::holds_alternative<std::monostate>(value)) return true; return false; }
void ValueLayout::Compile(const Schema& schema, const std::vector<uint32_t>& columns) {
    fields.clear(); fields.reserve(columns.size()); nullable = 0;
    for (size_t n = 0; n < columns.size(); ++n) {
        const auto& column = schema.columns.at(columns[n]);
        const bool variable = StringType(column.type);
        fields.push_back({columns[n], column.nullable ? static_cast<uint32_t>(nullable++) : UINT32_MAX,
            variable ? 0u : column.type == Type::kBool ? 1u : 8u, variable, variable && n + 1 == columns.size()});
    }
    header = fields.empty() ? 0 : 1 + (nullable + 7) / 8;
}
Status EncodeValue(const Schema& schema, const ValueLayout& layout, const Row& row, std::string* output) {
    if (!output || row.size() != schema.columns.size()) return Status::InvalidArgument("invalid compact row encoder arguments");
    size_t size = layout.header;
    for (const auto& field : layout.fields) {
        const auto& value = row[field.ordinal];
        auto status = Validate(schema.columns[field.ordinal], value); if (!status.ok()) return status;
        if (std::holds_alternative<std::monostate>(value)) continue;
        const size_t length = field.variable ? std::get<std::string>(value).size() : field.width;
        const size_t prefix = field.variable && !field.tail ? 4 : 0;
        if (length > UINT32_MAX || size > UINT32_MAX - length || prefix > UINT32_MAX - size - length)
            return Status::InvalidArgument("relational row exceeds engine limit");
        size += prefix + length;
    }
    std::string bytes; bytes.reserve(size); bytes.resize(layout.header, '\0');
    if (layout.header) bytes[0] = 2;
    for (const auto& field : layout.fields) {
        const auto& value = row[field.ordinal];
        if (std::holds_alternative<std::monostate>(value)) {
            bytes[1 + field.null_bit / 8] |= static_cast<char>(1u << (field.null_bit % 8)); continue;
        }
        if (field.variable) {
            const auto& text = std::get<std::string>(value);
            if (!field.tail) AppendNumber(&bytes, text.size(), 4);
            bytes.append(text);
        } else AppendNumber(&bytes, Number(schema.columns[field.ordinal].type, value), field.width);
    }
    *output = std::move(bytes); return {};
}
Status DecodeValue(const Schema& schema, const ValueLayout& layout, Slice bytes, Row* row) {
    if (!row || row->size() != schema.columns.size() || !bytes.valid() || bytes.size() > UINT32_MAX ||
        bytes.size() < layout.header || (layout.header && bytes.data()[0] != 2))
        return Status::Corruption("invalid compact relational row header");
    if (layout.nullable % 8 && (static_cast<uint8_t>(bytes.data()[layout.header - 1]) >> (layout.nullable % 8)))
        return Status::Corruption("nonzero reserved compact null bits");
    size_t at = layout.header;
    for (const auto& field : layout.fields) {
        const auto type = schema.columns[field.ordinal].type;
        auto& value = (*row)[field.ordinal];
        if (field.null_bit != UINT32_MAX &&
            (static_cast<uint8_t>(bytes.data()[1 + field.null_bit / 8]) & (1u << (field.null_bit % 8)))) {
            value = std::monostate{}; continue;
        }
        uint64_t bits;
        if (field.variable) {
            if (field.tail) bits = bytes.size() - at;
            else if (!ReadNumber(bytes, &at, 4, &bits)) return Status::Corruption("truncated compact field length");
            if (bits > bytes.size() - at) return Status::Corruption("truncated compact field");
            std::string text(bytes.data() + at, static_cast<size_t>(bits)); at += bits;
            if (type == Type::kText && !Utf8(text)) return Status::Corruption("malformed compact text");
            value = std::move(text);
        } else {
            if (!ReadNumber(bytes, &at, field.width, &bits)) return Status::Corruption("truncated compact number");
            auto status = FromNumber(type, bits, &value); if (!status.ok()) return status;
        }
    }
    return at == bytes.size() ? Status::OK() : Status::Corruption("trailing compact row data");
}
namespace {
void AppendId(std::string* key, uint64_t id, unsigned format) {
    unsigned width = 8;
    if (format == 2) {
        width = 1; for (uint64_t n = id >> 8; n; n >>= 8) ++width;
        key->push_back(static_cast<char>(width));
    }
    AppendNumber(key, id, width);
}
std::string Namespace(char kind, TableId table, unsigned format) {
    std::string key = format == 2 ? std::string(1, kind) : std::string("\0REL1", 5) + kind;
    AppendId(&key, table, format); return key;
}
}
std::string RowPrefix(TableId table, unsigned format) { return Namespace('R', table, format); }
std::string IndexTablePrefix(TableId table, unsigned format) { return Namespace('I', table, format); }
std::string ProgressTablePrefix(TableId table, unsigned format) { return Namespace('P', table, format); }
std::string IndexPrefix(TableId table, uint64_t index, unsigned format) {
    auto key = IndexTablePrefix(table, format); AppendId(&key, index, format); return key;
}
std::string ProgressKey(TableId table, uint64_t index, unsigned format) {
    auto key = ProgressTablePrefix(table, format); AppendId(&key, index, format); return key;
}
std::string CatalogKey() { return std::string("\0REL1C", 6); }
} // namespace axiom::relational::detail
