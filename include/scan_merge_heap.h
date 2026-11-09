#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace axiom::detail {

// A merge usually replaces the winner with the next head of the same cursor.
// Delay physical removal until the next operation: pop + push then needs one
// root repair instead of two heap traversals. A head's borrowed key may cease
// to exist after pop; neither replacement nor removal compares that old head.
// Storage belongs to the reader's exclusive, reusable cursor workspace.
template <class Entry, class Later>
class ScanMergeHeap {
public:
    ScanMergeHeap(std::vector<Entry>& entries, Later later)
        : entries_(entries), later_(later) {}
    void append(const Entry& entry) { entries_.push_back(entry); }
    void heapify() { std::make_heap(entries_.begin(), entries_.end(), later_); }
    bool empty() { FinishPop(); return entries_.empty(); }
    const Entry& top() { FinishPop(); return entries_.front(); }
    void pop() { FinishPop(); popped_ = true; }
    void push(const Entry& entry) {
        if (popped_) {
            popped_ = false;
            RepairRoot(entry);
        } else {
            entries_.push_back(entry);
            std::push_heap(entries_.begin(), entries_.end(), later_);
        }
    }
    void clear() { popped_ = false; entries_.clear(); }

private:
    void RepairRoot(Entry replacement) {
        size_t parent = 0;
        // parent < size/2 is the overflow-safe test for a left child.
        // Move the winning child up to the leaf, then insert the replacement
        // upward. Comparing replacement at every level would double the
        // comparisons when a cursor advances beyond the other heads.
        while (parent < entries_.size() / 2) {
            size_t child = 2 * parent + 1;
            if (child + 1 < entries_.size() && later_(entries_[child], entries_[child + 1]))
                ++child;
            entries_[parent] = entries_[child];
            parent = child;
        }
        while (parent != 0) {
            const size_t above = (parent - 1) / 2;
            if (!later_(entries_[above], replacement)) break;
            entries_[parent] = entries_[above];
            parent = above;
        }
        entries_[parent] = std::move(replacement);
    }
    void FinishPop() {
        if (!popped_) return;
        popped_ = false;
        Entry replacement = entries_.back();
        entries_.pop_back();
        if (!entries_.empty()) RepairRoot(std::move(replacement));
    }
    std::vector<Entry>& entries_;
    Later later_;
    bool popped_ = false;
};

}  // namespace axiom::detail
