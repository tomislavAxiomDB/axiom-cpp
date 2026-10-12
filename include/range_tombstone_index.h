#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include "record_format.h"
#include "heap_accounting.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <vector>
#include <utility>

namespace axiom {

struct RangeTombstoneView {
    Slice begin;
    Slice end;
    uint64_t sequence = 0;
};
using RangeTombstoneViews =
    TrackedHeapVector<RangeTombstoneView, TrackedHeapTag::kRangeTombstoneIo>;

// Immutable, owned interval coverage. One descriptor per original marker and
// one packed endpoint allocation: nested overlaps never duplicate history into
// a quadratic number of fragments. The balanced tree is implicit in sorted
// array intervals. Lookups allocate nothing and have logarithmic stack depth;
// the number of visited nodes can still be linear for overlapping histories.
class RangeTombstoneIndex {
    struct Node {
        size_t begin_offset = 0;
        size_t end_offset = 0;
        uint32_t begin_size = 0;
        uint32_t end_size = 0;
        uint64_t sequence = 0;
        uint64_t min_sequence = 0;
        uint64_t max_sequence = 0;
        uint32_t max_end = 0;
    };

public:
    RangeTombstoneIndex() = default;
    RangeTombstoneIndex(RangeTombstoneIndex&& other) noexcept
        : nodes_(std::move(other.nodes_)), endpoints_(std::move(other.endpoints_)),
          count_(std::exchange(other.count_, 0)),
          endpoint_bytes_(std::exchange(other.endpoint_bytes_, 0)) {}
    RangeTombstoneIndex& operator=(RangeTombstoneIndex&& other) noexcept {
        if (this != &other) {
            nodes_ = std::move(other.nodes_);
            endpoints_ = std::move(other.endpoints_);
            count_ = std::exchange(other.count_, 0);
            endpoint_bytes_ = std::exchange(other.endpoint_bytes_, 0);
        }
        return *this;
    }
    RangeTombstoneIndex(const RangeTombstoneIndex&) = delete;
    RangeTombstoneIndex& operator=(const RangeTombstoneIndex&) = delete;

    static std::optional<size_t> RequiredBytes(size_t count, size_t endpoints) {
        if (count > UINT32_MAX || count > (SIZE_MAX - sizeof(RangeTombstoneIndex)) / sizeof(Node))
            return std::nullopt;
        const size_t fixed = sizeof(RangeTombstoneIndex) + count * sizeof(Node);
        if (endpoints > SIZE_MAX - fixed) return std::nullopt;
        return fixed + endpoints;
    }

    // byte_limit bounds the requested object/descriptor/endpoint bytes, not
    // allocator bookkeeping. Validate before allocation; failure preserves out.
    // The caller must keep the input slices valid only until this call returns.
    template <class Allocator = std::allocator<RangeTombstoneView>>
    static Status Build(const std::vector<RangeTombstoneView, Allocator>& input,
                        size_t byte_limit, RangeTombstoneIndex* out) {
        if (!out) return Status::InvalidArgument("missing range-index output");
        if (input.size() > UINT32_MAX || input.size() >
            (SIZE_MAX - sizeof(RangeTombstoneIndex)) / sizeof(Node))
            return Status::InvalidArgument("range-index descriptor count overflows");
        size_t bytes = sizeof(RangeTombstoneIndex) + input.size() * sizeof(Node);
        size_t endpoints = 0;
        for (const auto& marker : input) {
            if (!marker.begin.valid() || !marker.end.valid() ||
                marker.begin.size() > UINT32_MAX || marker.end.size() > UINT32_MAX ||
                marker.begin.compare(marker.end) >= 0 || marker.sequence > kMaxRecordSequence)
                return Status::InvalidArgument("invalid range tombstone");
            if (marker.begin.size() > SIZE_MAX - marker.end.size())
                return Status::InvalidArgument("range endpoint bytes overflow");
            const size_t length = marker.begin.size() + marker.end.size();
            if (length > SIZE_MAX - bytes)
                return Status::InvalidArgument("range-index bytes overflow");
            bytes += length;
            endpoints += length;
        }
        if (bytes > byte_limit) return Status::Busy("range-index memory admission exceeded");
        try {
            RangeTombstoneIndex next;
            next.count_ = input.size();
            next.endpoint_bytes_ = endpoints;
            next.nodes_.resize(next.count_);
            next.endpoints_.resize(endpoints);
            size_t offset = 0;
            for (size_t i = 0; i < input.size(); ++i) {
                const auto& marker = input[i];
                Node& node = next.nodes_[i];
                node.begin_offset = offset;
                node.begin_size = static_cast<uint32_t>(marker.begin.size());
                if (!marker.begin.empty())
                    std::memcpy(next.endpoints_.data() + offset, marker.begin.data(), marker.begin.size());
                offset += marker.begin.size();
                node.end_offset = offset;
                node.end_size = static_cast<uint32_t>(marker.end.size());
                std::memcpy(next.endpoints_.data() + offset, marker.end.data(), marker.end.size());
                offset += marker.end.size();
                node.sequence = marker.sequence;
            }
            if (next.count_) {
                std::sort(next.nodes_.data(), next.nodes_.data() + next.count_,
                    [&](const Node& a, const Node& b) {
                        const int begin = next.Begin(a).compare(next.Begin(b));
                        if (begin != 0) return begin < 0;
                        if (a.sequence != b.sequence) return a.sequence > b.sequence;
                        return next.End(a).compare(next.End(b)) < 0;
                    });
                next.Augment(0, next.count_);
            }
            *out = std::move(next);
            return Status::OK();
        } catch (const std::bad_alloc&) {
            return Status::Busy("range-index allocation failed");
        }
    }

    size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    uint64_t MinSequence() const { return count_ ? nodes_[count_ / 2].min_sequence : 0; }
    uint64_t MaxSequence() const { return count_ ? nodes_[count_ / 2].max_sequence : 0; }
    size_t RequestedBytes() const {
        return sizeof(*this) + count_ * sizeof(Node) + endpoint_bytes_;
    }
    std::optional<RangeTombstoneView> Entry(size_t index) const {
        if (index >= count_) return std::nullopt;
        const Node& node = nodes_[index];
        return RangeTombstoneView{Begin(node), End(node), node.sequence};
    }

    // Read bounds are exclusive, matching VersionRetention. Sequence zero is
    // a real marker, so absence is represented by optional, never by zero.
    std::optional<uint64_t> CoveringSequence(Slice key, uint64_t read_before = UINT64_MAX) const {
        const auto marker = CoveringRange(key, read_before);
        return marker ? std::optional<uint64_t>(marker->sequence) : std::nullopt;
    }
    // Borrowed endpoints have the same lifetime as this immutable index. A
    // reader can seek over covered source intervals without materializing keys.
    std::optional<RangeTombstoneView> CoveringRange(Slice key, uint64_t read_before = UINT64_MAX) const {
        if (!key.valid() || !count_ || read_before == 0) return std::nullopt;
        const Node* best = nullptr;
        Query(0, count_, key, read_before, best);
        return best ? std::optional<RangeTombstoneView>({Begin(*best), End(*best), best->sequence}) : std::nullopt;
    }
    bool Covers(Slice key, uint64_t point_sequence, uint64_t read_before = UINT64_MAX) const {
        const auto covering = CoveringSequence(key, read_before);
        return covering && point_sequence < *covering;
    }

private:
    Slice Begin(const Node& node) const {
        return Slice(endpoints_.data() + node.begin_offset, node.begin_size);
    }
    Slice End(const Node& node) const {
        return Slice(endpoints_.data() + node.end_offset, node.end_size);
    }
    size_t Augment(size_t first, size_t last) {
        const size_t middle = first + (last - first) / 2;
        Node& node = nodes_[middle];
        node.max_end = static_cast<uint32_t>(middle);
        node.min_sequence = node.max_sequence = node.sequence;
        const auto absorb = [&](size_t child_index) {
            const Node& child = nodes_[child_index];
            node.min_sequence = std::min(node.min_sequence, child.min_sequence);
            node.max_sequence = std::max(node.max_sequence, child.max_sequence);
            if (End(nodes_[node.max_end]).compare(End(nodes_[child.max_end])) < 0)
                node.max_end = child.max_end;
        };
        if (first < middle) absorb(Augment(first, middle));
        if (middle + 1 < last) absorb(Augment(middle + 1, last));
        return middle;
    }
    void Query(size_t first, size_t last, Slice key, uint64_t before,
               const Node*& best) const {
        if (first == last) return;
        const size_t middle = first + (last - first) / 2;
        const Node& node = nodes_[middle];
        if (node.min_sequence >= before || (best && node.max_sequence <= best->sequence) ||
            Begin(nodes_[first]).compare(key) > 0 || End(nodes_[node.max_end]).compare(key) <= 0)
            return;
        if (node.sequence < before && (!best || node.sequence > best->sequence) &&
            Begin(node).compare(key) <= 0 && key.compare(End(node)) < 0)
            best = &node;
        // Visit the side with the newest possible winner first. Every prune
        // remains conservative when a read bound excludes that newest marker.
        const size_t left = first + (middle - first) / 2;
        const size_t right = middle + 1 + (last - middle - 1) / 2;
        const bool right_first = middle + 1 < last &&
            (first == middle || nodes_[right].max_sequence > nodes_[left].max_sequence);
        if (right_first) {
            Query(middle + 1, last, key, before, best);
            Query(first, middle, key, before, best);
        } else {
            Query(first, middle, key, before, best);
            Query(middle + 1, last, key, before, best);
        }
    }

    TrackedHeapVector<Node, TrackedHeapTag::kRangeTombstones> nodes_;
    TrackedHeapVector<uint8_t, TrackedHeapTag::kRangeTombstones> endpoints_;
    size_t count_ = 0;
    size_t endpoint_bytes_ = 0;
};

} // namespace axiom
