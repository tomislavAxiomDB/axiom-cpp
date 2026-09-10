#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace axiom::detail {

// A bounded tournament for high-fan-in merges. Internal nodes retain both a
// representative minimum and the exact equal-key contributor mask. Updating a
// cursor costs log2(next_power_of_two(inputs)) comparisons; collecting ties
// needs no additional key comparisons. No keys, values, or per-record storage
// are copied. The caller must update after every cursor advance, and must not
// retain key views across an advance of their owning cursor.
class MergeCursorTournament {
public:
    template <class Live, class Compare>
    void Reset(size_t count, Live&& live, Compare&& compare) {
        if (count > 64) throw std::invalid_argument("merge tournament fan-in exceeds 64");
        count_ = count;
        leaves_ = 1;
        while (leaves_ < count) leaves_ *= 2;
        nodes_.assign(leaves_ * 2, Node{});
        for (size_t i = 0; i < count; ++i)
            if (live(i)) nodes_[leaves_ + i] = Node{i, UINT64_C(1) << i};
        for (size_t i = leaves_; i-- > 1;) Rebuild(i, compare);
    }

    template <class Compare>
    void Update(size_t cursor, bool live, Compare&& compare) {
        if (cursor >= count_) throw std::out_of_range("merge tournament cursor");
        size_t node = leaves_ + cursor;
        nodes_[node] = live ? Node{cursor, UINT64_C(1) << cursor} : Node{};
        while ((node /= 2) != 0) Rebuild(node, compare);
    }

    uint64_t MinimumContributors() const {
        return nodes_.empty() ? 0 : nodes_[1].contributors;
    }

private:
    struct Node {
        size_t winner = 0;
        uint64_t contributors = 0;
    };
    template <class Compare>
    void Rebuild(size_t index, Compare&& compare) {
        const Node& left = nodes_[index * 2];
        const Node& right = nodes_[index * 2 + 1];
        if (left.contributors == 0) { nodes_[index] = right; return; }
        if (right.contributors == 0) { nodes_[index] = left; return; }
        const int order = compare(left.winner, right.winner);
        nodes_[index] = order <= 0 ? left : right;
        if (order == 0) nodes_[index].contributors |= right.contributors;
    }
    size_t count_ = 0;
    size_t leaves_ = 1;
    std::vector<Node> nodes_;  // <= 2048 bytes, allocated once per range
};

}  // namespace axiom::detail
