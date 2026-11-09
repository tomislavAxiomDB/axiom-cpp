#include "scan_merge_heap.h"

#include <cstdint>
#include <iostream>
#include <queue>
#include <random>
#include <stdexcept>

namespace {
void Require(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}
struct Entry {
    int key;
    uint64_t recency;
    bool deferred;
};
struct Later {
    bool reverse;
    size_t* calls;
    bool operator()(const Entry& a, const Entry& b) const {
        ++*calls;
        if (a.key != b.key) return reverse ? a.key < b.key : a.key > b.key;
        if (a.deferred != b.deferred) return a.deferred;
        return a.recency < b.recency;
    }
};
bool Equal(const Entry& a, const Entry& b) {
    return a.key == b.key && a.recency == b.recency && a.deferred == b.deferred;
}
}

int main() {
    try {
        std::vector<Entry> storage;
        std::mt19937_64 rng(20261109);
        for (bool reverse : {false, true}) {
            for (size_t count : {size_t{1}, size_t{2}, size_t{3}, size_t{32}, size_t{257}}) {
                size_t actual_calls = 0, reference_calls = 0;
                axiom::detail::ScanMergeHeap<Entry, Later> heap(storage, {reverse, &actual_calls});
                std::priority_queue<Entry, std::vector<Entry>, Later> reference({reverse, &reference_calls});
                auto entry = [&] { return Entry{int(rng() % 31), rng() % 50, bool(rng() & 1)}; };
                for (size_t i = 0; i < count; ++i) {
                    const auto next = entry(); heap.append(next); reference.push(next);
                }
                heap.heapify();
                for (size_t i = 0; i < 10000; ++i) {
                    Require(heap.empty() == reference.empty(), "empty state differs");
                    if (!reference.empty()) {
                        Require(Equal(heap.top(), reference.top()), "winner ordering differs");
                        heap.pop(); reference.pop();
                    }
                    // Both fused replacement and standalone removal/insertion;
                    // duplicate keys, older versions, deferred boundaries, and
                    // direction changes all use the same retained storage.
                    if (i % 3 != 0) {
                        const auto next = entry(); heap.push(next); reference.push(next);
                    }
                    if (i % 7 == 0) {
                        const auto next = entry(); heap.push(next); reference.push(next);
                    }
                }
                while (!reference.empty()) {
                    Require(Equal(heap.top(), reference.top()), "drain order differs");
                    heap.pop(); reference.pop();
                }
                Require(heap.empty(), "drain retained a head");
                heap.clear();
            }
        }
        // Merging interleaved sorted runs must actually eliminate comparisons,
        // not merely wrap the same pop_heap/push_heap implementation.
        size_t actual = 0, baseline = 0;
        axiom::detail::ScanMergeHeap<Entry, Later> heap(storage, {false, &actual});
        std::priority_queue<Entry, std::vector<Entry>, Later> reference({false, &baseline});
        constexpr int streams = 128;
        for (int i = streams - 1; i >= 0; --i) {
            const Entry next{i, 0, false}; heap.append(next); reference.push(next);
        }
        heap.heapify();
        Require(actual < baseline, "bulk heap construction did not reduce comparisons");
        actual = baseline = 0;
        for (int i = 0; i < 100000; ++i) {
            Require(Equal(heap.top(), reference.top()), "merge output differs");
            Entry next = heap.top(); next.key += streams;
            heap.pop(); reference.pop(); heap.push(next); reference.push(next);
        }
        Require(actual < baseline, "fused winner replacement did not reduce comparisons");
        std::cout << "merge comparisons: replacement=" << actual << " prior=" << baseline << '\n';
        heap.clear();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
