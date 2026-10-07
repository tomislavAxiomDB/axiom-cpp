#pragma once
#include "axiom/encoding.h"
#include <algorithm>
#include <stdexcept>
#include <vector>

namespace graph_workload {
struct Model {
    uint64_t records, degree, vertices, edges;
    Model(uint64_t population, uint64_t outgoing) : records(population), degree(outgoing), vertices(0), edges(0) {
        if (!degree || degree == UINT64_MAX || !records) throw std::invalid_argument("invalid graph shape");
        vertices = records / (degree + 1) + (records % (degree + 1) != 0);
        if (vertices <= degree) throw std::invalid_argument("graph needs more vertices than outgoing neighbors");
        edges = records - vertices;
    }
    uint64_t Degree(uint64_t vertex) const {
        if (vertex >= vertices || vertex > edges / degree) return 0;
        return std::min(degree, edges - vertex * degree);
    }
    uint64_t Neighbor(uint64_t vertex, uint64_t rank) const {
        const auto count = Degree(vertex);
        if (rank >= count) throw std::out_of_range("graph neighbor rank");
        const auto wrapped = vertex + count >= vertices ? vertex + count - vertices + 1 : 0;
        return rank < wrapped ? rank : vertex + 1 + rank - wrapped;
    }
    std::string Key(uint64_t record) const {
        if (record >= records) throw std::out_of_range("graph record");
        if (record < vertices) return axiom::encoding::Vertex(record);
        const auto ordinal = record - vertices;
        const auto vertex = ordinal / degree, offset = ordinal % degree;
        return axiom::encoding::Edge(vertex, 0, (vertex + offset + 1) % vertices);
    }
};
inline void Payload(axiom::Slice key, std::vector<uint8_t>* value) {
    if (key.empty()) throw std::invalid_argument("empty graph key");
    for (size_t i = 0; i < value->size(); ++i)
        (*value)[i] = static_cast<uint8_t>(static_cast<uint8_t>(key.data()[i % key.size()]) ^ (i * 131 + 17));
}
}
