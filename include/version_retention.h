#pragma once

#include "heap_accounting.h"
#include "record_format.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace axiom {

// One plan per flush/compaction, proportional to concurrent readers. Bounds
// are exclusive: a reader at B can see records whose sequence is below B.
class VersionRetention {
public:
    using Boundaries = TrackedHeapVector<uint64_t, TrackedHeapTag::kSnapshotReaders>;
    explicit VersionRetention(Boundaries read_before = {},
                              uint64_t committed_before = UINT64_MAX)
        : boundaries_(std::move(read_before)), committed_before_(committed_before) {
        std::sort(boundaries_.begin(), boundaries_.end(), std::greater<uint64_t>());
        boundaries_.erase(std::unique(boundaries_.begin(), boundaries_.end()), boundaries_.end());
        // Boundary zero sees no values, but it still pins later tombstones:
        // a transaction must detect an insert/delete cycle after its snapshot.
    }

    template <typename Allocator>
    explicit VersionRetention(const std::vector<uint64_t, Allocator>& read_before,
                              uint64_t committed_before = UINT64_MAX)
        : VersionRetention(Boundaries(read_before.begin(), read_before.end()), committed_before) {}

    class Cursor {
    public:
        explicit Cursor(const VersionRetention& plan) : plan_(plan) {}
        void ResetKey() { boundary_ = 0; first_ = true; committed_seen_ = false; merge_chain_ = false; }
        // Call in descending sequence order within each user key.
        bool Keep(uint64_t sequence, RecordType type = RecordType::kPut) {
            bool keep = first_ || merge_chain_ || sequence >= plan_.committed_before_;
            first_ = false;
            if (!committed_seen_ && sequence < plan_.committed_before_) {
                keep = true;
                committed_seen_ = true;
            }
            while (boundary_ < plan_.boundaries_.size() &&
                   sequence < plan_.boundaries_[boundary_]) {
                keep = true;
                ++boundary_;
            }
            // A selected operand requires every older operand through its
            // base/deletion. Snapshot boundaries may select additional chains.
            merge_chain_ = keep && type == RecordType::kMerge;
            return keep;
        }
    private:
        const VersionRetention& plan_;
        size_t boundary_ = 0;
        bool first_ = true;
        bool committed_seen_ = false;
        bool merge_chain_ = false;
    };

    bool NeedsHistory() const {
        return !boundaries_.empty() || committed_before_ != UINT64_MAX;
    }
    bool HasReaders() const { return !boundaries_.empty(); }
    uint64_t OldestReadBefore() const {
        return boundaries_.empty() ? committed_before_
            : std::min(committed_before_, boundaries_.back());
    }
    bool NeedsHistoryForRun(uint64_t maximum_sequence) const {
        return committed_before_ <= maximum_sequence ||
            (!boundaries_.empty() && boundaries_.back() <= maximum_sequence);
    }
    bool HasSnapshotInside(uint64_t minimum_sequence, uint64_t maximum_sequence) const {
        for (uint64_t boundary : boundaries_) {
            if (boundary > maximum_sequence) continue;
            if (boundary > minimum_sequence) return true;
            break;
        }
        return false;
    }
    bool CanDropTombstone(uint64_t sequence, uint64_t outside_before) const {
        return sequence < outside_before && sequence < committed_before_ &&
            (boundaries_.empty() || sequence < boundaries_.back());
    }

private:
    Boundaries boundaries_;
    uint64_t committed_before_;
};

}  // namespace axiom
