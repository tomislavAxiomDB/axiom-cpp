#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace axiom::encoding {

// V1 reference key encoding. Fields sort by type (unsigned, signed, bytes),
// then by numeric/unsigned-byte value. A shorter tuple sorts before extensions.
// Strings are binary bytes; locale/collation and floating-point rules are not
// implicit. Table schemas should use a consistent type at each key position.
using Field = std::variant<uint64_t, int64_t, std::string>;

class Tuple {
public:
    Tuple& Unsigned(uint64_t value);
    Tuple& Signed(int64_t value);
    Tuple& Bytes(Slice value);
    // Prefix excludes the tuple terminator, for scans matching leading fields.
    const std::string& prefix() const { return fields_; }
    std::string Encode() const;
    void AppendTo(std::string* output) const;
private:
    std::string fields_;
};

// Require one complete tuple and consume every input byte. On an error the
// caller's output is unchanged. Decode is independent of any database instance.
Status DecodeTuple(Slice encoded, std::vector<Field>* output);

// Exclusive upper bound for every string beginning with prefix. No value means
// unbounded (empty prefix or an all-0xff prefix).
std::optional<std::string> PrefixSuccessor(Slice prefix);

std::string TablePrefix(uint32_t table);
std::string TableRow(uint32_t table, const Tuple& primary_key);
std::string IndexPrefix(uint32_t table, uint32_t index);
std::string IndexValuePrefix(uint32_t table, uint32_t index, const Tuple& fields);
std::string IndexEntry(uint32_t table, uint32_t index, const Tuple& fields,
                       const Tuple& primary_key);
std::string Vertex(uint64_t vertex);
std::string AdjacencyPrefix(uint64_t vertex);
std::string AdjacencyPrefix(uint64_t vertex, uint32_t label);
std::string Edge(uint64_t vertex, uint32_t label, uint64_t neighbor);

} // namespace axiom::encoding
