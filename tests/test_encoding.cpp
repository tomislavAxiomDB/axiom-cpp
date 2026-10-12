#include "axiom/encoding.h"

#include <algorithm>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
namespace enc = axiom::encoding;
using Fields = std::vector<enc::Field>;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
enc::Tuple Build(const Fields& fields) {
    enc::Tuple tuple;
    for (const auto& field : fields) {
        if (const auto* value = std::get_if<uint64_t>(&field)) tuple.Unsigned(*value);
        else if (const auto* value = std::get_if<int64_t>(&field)) tuple.Signed(*value);
        else tuple.Bytes(std::get<std::string>(field));
    }
    return tuple;
}
uint64_t Next(uint64_t& state) {
    state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
    return state * UINT64_C(2685821657736338717);
}

void Ordering() {
    std::vector<Fields> models{{}};
    for (const uint64_t value : {uint64_t{0}, uint64_t{1}, uint64_t{255}, uint64_t{256}, UINT64_MAX})
        models.push_back({value});
    for (const int64_t value : {INT64_MIN, int64_t{-256}, int64_t{-1}, int64_t{0}, int64_t{256}, INT64_MAX})
        models.push_back({value});
    for (const auto& value : {std::string{}, std::string("a"), std::string("aa"),
                             std::string("a\0", 2), std::string("\0\xff", 2), std::string(1, '\xff')})
        models.push_back({value});
    uint64_t seed = 77;
    for (unsigned trial = 0; trial < 3000; ++trial) {
        Fields model;
        const unsigned count = Next(seed) % 6;
        for (unsigned i = 0; i < count; ++i) {
            const uint64_t number = Next(seed);
            if (number % 3 == 0) model.emplace_back(number);
            else if (number % 3 == 1) model.emplace_back(
                std::numeric_limits<int64_t>::min() + static_cast<int64_t>(number >> 1));
            else {
                std::string bytes;
                const auto length = Next(seed) % 17;
                for (uint64_t b = 0; b < length; ++b) bytes.push_back(static_cast<char>(Next(seed)));
                model.emplace_back(std::move(bytes));
            }
        }
        models.push_back(std::move(model));
    }
    std::sort(models.begin(), models.end());
    std::string previous;
    for (size_t i = 0; i < models.size(); ++i) {
        const auto bytes = Build(models[i]).Encode();
        Fields decoded;
        Require(enc::DecodeTuple(bytes, &decoded).ok() && decoded == models[i], "tuple did not round trip");
        if (i) Require(previous <= bytes && ((previous == bytes) == (models[i - 1] == models[i])),
                       "encoding changed tuple order or collided");
        previous = bytes;
    }
    Require(enc::Tuple{}.Encode() == std::string(1, '\0'), "empty tuple format changed");
    Require(enc::Tuple{}.Signed(INT64_MIN).Encode() == std::string(1, '\2') + std::string(9, '\0'),
            "signed minimum format changed");
    Require(enc::Tuple{}.Unsigned(UINT64_MAX).Encode() == std::string(1, '\1') + std::string(8, '\xff') + '\0',
            "unsigned maximum format changed");
    Require(enc::Tuple{}.Bytes(std::string("\0\xff", 2)).Encode() == std::string("\3\0\xff\xff\0\0\0", 7),
            "binary byte escaping changed");
    enc::Tuple alias; alias.Unsigned(17).Bytes("prefix");
    const auto captured = alias.prefix(); alias.Bytes(alias.prefix());
    Fields decoded;
    Require(enc::DecodeTuple(alias.Encode(), &decoded).ok() && std::get<std::string>(decoded.back()) == captured,
            "encoding aliased its own input");
}

void Rejections() {
    const auto complete = enc::Tuple{}.Unsigned(42).Bytes(std::string("a\0b", 3)).Signed(-1).Encode();
    const Fields original{uint64_t{7}, std::string("unchanged")};
    for (size_t size = 0; size < complete.size(); ++size) {
        auto output = original;
        Require(enc::DecodeTuple(axiom::Slice(complete.data(), size), &output).IsCorruption() && output == original,
                "truncated tuple accepted or output changed on error");
    }
    for (const auto& invalid : {complete + '\0', std::string("\4\0", 2),
                               std::string("\3\0\1\0\0", 5), std::string("\3\0", 2)}) {
        auto output = original;
        Require(enc::DecodeTuple(invalid, &output).IsCorruption() && output == original,
                "malformed tuple accepted");
    }
    auto output = original;
    Require(enc::DecodeTuple(axiom::Slice(nullptr, 1), &output).IsInvalidArgument() && output == original,
            "invalid tuple input accepted");
    Require(enc::DecodeTuple(complete, nullptr).IsInvalidArgument(), "null output accepted");
}

bool InPrefixRange(const std::string& key, const std::string& prefix) {
    const auto upper = enc::PrefixSuccessor(prefix);
    return key >= prefix && (!upper || key < *upper);
}
void Prefixes() {
    Require(!enc::PrefixSuccessor("") && !enc::PrefixSuccessor(std::string(4, '\xff')),
            "unbounded prefix acquired an upper bound");
    Require(enc::PrefixSuccessor(std::string("ab\xff", 3)) == std::optional<std::string>("ac"),
            "prefix carry is incorrect");
    Require(enc::PrefixSuccessor(std::string(1, '\0')) == std::optional<std::string>(std::string(1, '\1')),
            "zero prefix successor is incorrect");
    const std::vector<std::string> prefixes{"", "a", "ab", std::string("a\xff", 2),
                                          std::string(1, '\xff'), std::string(1, '\0')};
    std::vector<std::string> keys = prefixes;
    for (const auto& prefix : prefixes)
        for (const auto& suffix : prefixes) keys.push_back(prefix + suffix);
    for (const auto& prefix : prefixes)
        for (const auto& key : keys)
            Require(InPrefixRange(key, prefix) == (key.compare(0, prefix.size(), prefix) == 0),
                    "prefix range contains wrong byte strings");

    std::set<std::string> graph;
    for (uint64_t vertex : {uint64_t{0}, uint64_t{1}, UINT64_MAX}) {
        graph.insert(enc::Vertex(vertex));
        for (uint32_t label : {uint32_t{0}, uint32_t{1}, UINT32_MAX})
            for (uint64_t neighbor : {uint64_t{0}, uint64_t{1}, uint64_t{2}, UINT64_MAX})
                Require(graph.insert(enc::Edge(vertex, label, neighbor)).second, "graph key collision");
    }
    const auto count = [&](const std::string& prefix) {
        return std::count_if(graph.begin(), graph.end(), [&](const auto& key) { return InPrefixRange(key, prefix); });
    };
    for (uint64_t vertex : {uint64_t{0}, uint64_t{1}, UINT64_MAX}) {
        Require(count(enc::AdjacencyPrefix(vertex)) == 12, "vertex adjacency range is incorrect");
        for (uint32_t label : {uint32_t{0}, uint32_t{1}, UINT32_MAX})
            Require(count(enc::AdjacencyPrefix(vertex, label)) == 4, "label adjacency range is incorrect");
    }
    const auto fields = enc::Tuple{}.Bytes(std::string("a\0b", 3));
    const auto prefix = enc::IndexValuePrefix(7, 2, fields);
    const auto a = enc::IndexEntry(7, 2, fields, enc::Tuple{}.Unsigned(4));
    const auto b = enc::IndexEntry(7, 2, fields, enc::Tuple{}.Unsigned(5));
    Require(a < b && InPrefixRange(a, prefix) && InPrefixRange(b, prefix), "index tie-break order changed");
    Require(!InPrefixRange(enc::IndexEntry(7, 3, fields, {}), prefix) &&
            !InPrefixRange(enc::IndexEntry(8, 2, fields, {}), prefix), "index crossed a namespace boundary");
    Require(enc::IndexEntry(7, 2, enc::Tuple{}.Unsigned(1), enc::Tuple{}.Unsigned(2).Unsigned(3)) !=
            enc::IndexEntry(7, 2, enc::Tuple{}.Unsigned(1).Unsigned(2), enc::Tuple{}.Unsigned(3)),
            "index tuple boundaries are ambiguous");
    Require(InPrefixRange(enc::TableRow(7, fields), enc::TablePrefix(7)) &&
            !InPrefixRange(enc::TableRow(8, fields), enc::TablePrefix(7)) &&
            !InPrefixRange(a, enc::TablePrefix(7)), "table prefix includes another namespace");
}
}

int main() {
    try {
        Ordering(); Rejections();
        Prefixes();
        std::cout << "PASS ordered tuples and table/index/graph key layouts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
