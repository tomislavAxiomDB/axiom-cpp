#include "axiom/encoding.h"

#include <limits>
#include <stdexcept>

namespace axiom::encoding {
namespace {
constexpr uint8_t kEnd = 0, kUnsigned = 1, kSigned = 2, kBytes = 3;
constexpr uint64_t kSign = uint64_t{1} << 63;
void AppendNumber(std::string& output, uint64_t value, unsigned width) {
    for (unsigned remaining = width; remaining != 0; --remaining)
        output.push_back(static_cast<char>(value >> ((remaining - 1) * 8)));
}
bool ReadNumber(Slice input, size_t* offset, uint64_t* value) {
    if (input.size() - *offset < 8) return false;
    *value = 0;
    for (unsigned i = 0; i < 8; ++i)
        *value = (*value << 8) | static_cast<uint8_t>(input.data()[(*offset)++]);
    return true;
}
}

Tuple& Tuple::Unsigned(uint64_t value) {
    char encoded[9]; encoded[0] = kUnsigned;
    for (unsigned i = 0; i < 8; ++i) encoded[i + 1] = static_cast<char>(value >> ((7 - i) * 8));
    fields_.append(encoded, sizeof(encoded)); return *this;
}
Tuple& Tuple::Signed(int64_t value) {
    const uint64_t ordered = static_cast<uint64_t>(value) ^ kSign;
    char encoded[9]; encoded[0] = kSigned;
    for (unsigned i = 0; i < 8; ++i) encoded[i + 1] = static_cast<char>(ordered >> ((7 - i) * 8));
    fields_.append(encoded, sizeof(encoded)); return *this;
}
Tuple& Tuple::Bytes(Slice value) {
    if (!value.valid()) throw std::invalid_argument("invalid tuple bytes");
    // Finish reading before mutating fields_, including Bytes(prefix()).
    std::string encoded(1, kBytes);
    for (char byte : value.view()) {
        encoded.push_back(byte);
        if (byte == 0) encoded.push_back(static_cast<char>(255));
    }
    encoded.append(2, '\0'); fields_.append(encoded);
    return *this;
}
std::string Tuple::Encode() const {
    auto result = fields_; result.push_back(kEnd); return result;
}
void Tuple::AppendTo(std::string* output) const {
    if (!output) throw std::invalid_argument("null tuple output");
    output->append(fields_); output->push_back(kEnd);
}

Status DecodeTuple(Slice input, std::vector<Field>* output) {
    if (!output || !input.valid()) return Status::InvalidArgument("invalid tuple input/output");
    try {
        std::vector<Field> decoded;
        size_t offset = 0;
        while (offset < input.size()) {
            const auto type = static_cast<uint8_t>(input.data()[offset++]);
            if (type == kEnd) {
                if (offset != input.size()) return Status::Corruption("trailing tuple bytes");
                *output = std::move(decoded); return {};
            }
            if (type == kUnsigned || type == kSigned) {
                uint64_t value;
                if (!ReadNumber(input, &offset, &value)) return Status::Corruption("truncated tuple integer");
                if (type == kUnsigned) decoded.emplace_back(value);
                else {
                    // Avoid implementation-defined unsigned-to-signed overflow.
                    const int64_t signed_value = value < kSign
                        ? std::numeric_limits<int64_t>::min() + static_cast<int64_t>(value)
                        : static_cast<int64_t>(value - kSign);
                    decoded.emplace_back(signed_value);
                }
            } else if (type == kBytes) {
                std::string bytes;
                bool ended = false;
                while (offset < input.size()) {
                    const char byte = input.data()[offset++];
                    if (byte != 0) { bytes.push_back(byte); continue; }
                    if (offset == input.size()) return Status::Corruption("truncated tuple escape");
                    const auto escape = static_cast<uint8_t>(input.data()[offset++]);
                    if (escape == 0) { ended = true; break; }
                    if (escape != 255) return Status::Corruption("invalid tuple escape");
                    bytes.push_back('\0');
                }
                if (!ended) return Status::Corruption("unterminated tuple bytes");
                decoded.emplace_back(std::move(bytes));
            } else return Status::Corruption("unknown tuple field type");
        }
        return Status::Corruption("unterminated tuple");
    } catch (const std::bad_alloc&) { return Status::Busy("tuple decoding allocation failed"); }
      catch (const std::length_error&) { return Status::InvalidArgument("tuple is too large"); }
}

std::optional<std::string> PrefixSuccessor(Slice prefix) {
    if (!prefix.valid()) throw std::invalid_argument("invalid key prefix");
    auto result = prefix.ToString();
    for (size_t length = result.size(); length != 0; --length) {
        const auto byte = static_cast<uint8_t>(result[length - 1]);
        if (byte == 255) continue;
        result.resize(length); result.back() = static_cast<char>(byte + 1);
        return result;
    }
    return std::nullopt;
}
std::string TablePrefix(uint32_t table) {
    std::string key(1, 'R'); AppendNumber(key, table, 4); return key;
}
std::string TableRow(uint32_t table, const Tuple& primary_key) {
    auto key = TablePrefix(table); primary_key.AppendTo(&key); return key;
}
std::string IndexPrefix(uint32_t table, uint32_t index) {
    std::string key(1, 'I'); AppendNumber(key, table, 4); AppendNumber(key, index, 4); return key;
}
std::string IndexValuePrefix(uint32_t table, uint32_t index, const Tuple& fields) {
    auto key = IndexPrefix(table, index); fields.AppendTo(&key); return key;
}
std::string IndexEntry(uint32_t table, uint32_t index, const Tuple& fields,
                       const Tuple& primary_key) {
    auto key = IndexValuePrefix(table, index, fields); primary_key.AppendTo(&key); return key;
}
std::string Vertex(uint64_t vertex) {
    std::string key(1, 'V'); AppendNumber(key, vertex, 8); return key;
}
std::string AdjacencyPrefix(uint64_t vertex) {
    std::string key(1, 'E'); AppendNumber(key, vertex, 8); return key;
}
std::string AdjacencyPrefix(uint64_t vertex, uint32_t label) {
    auto key = AdjacencyPrefix(vertex); AppendNumber(key, label, 4); return key;
}
std::string Edge(uint64_t vertex, uint32_t label, uint64_t neighbor) {
    auto key = AdjacencyPrefix(vertex, label); AppendNumber(key, neighbor, 8); return key;
}
} // namespace axiom::encoding
