#include "range_tombstone_index.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
std::atomic<bool> reject_allocation{false};
}
void* operator new(std::size_t bytes) {
    if (reject_allocation.load(std::memory_order_relaxed)) throw std::bad_alloc();
    if (void* p = std::malloc(bytes == 0 ? 1 : bytes)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using Marker = std::tuple<std::string, std::string, uint64_t>;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
std::vector<axiom::RangeTombstoneView> Views(const std::vector<Marker>& markers) {
    std::vector<axiom::RangeTombstoneView> views;
    for (const auto& [begin, end, sequence] : markers) views.push_back({begin, end, sequence});
    return views;
}
std::optional<uint64_t> Model(const std::vector<Marker>& markers,
                              const std::string& key, uint64_t before) {
    std::optional<uint64_t> best;
    for (const auto& [begin, end, sequence] : markers)
        if (begin <= key && key < end && sequence < before && (!best || sequence > *best))
            best = sequence;
    return best;
}
std::string Number(uint32_t n) {
    std::string result(4, '\0');
    for (unsigned i = 0; i < 4; ++i) result[i] = static_cast<char>(n >> (24 - i * 8));
    return result;
}

void BoundariesAndOwnership() {
    std::vector<Marker> markers{{"", "a", 0}, {"a", "z", 10},
        {"a", "m", 20}, {"m", "z", 30}, {"ab", "abc", 15},
        {std::string("\0\xff", 2), std::string("\xff\0", 2), 40}};
    axiom::RangeTombstoneIndex index;
    Check(axiom::RangeTombstoneIndex::Build(Views(markers), SIZE_MAX, &index));
    Require(index.size() == markers.size(), "range index lost original markers");
    const std::vector<std::string> keys{"", std::string("\0", 1), std::string("\0\xff", 2),
        "a", "ab", "abc", "m", "z", std::string("\xff\0", 2), std::string("\xff\xff", 2)};
    for (const auto& key : keys)
        for (const uint64_t before : {uint64_t{0}, uint64_t{1}, uint64_t{10}, uint64_t{11},
              uint64_t{20}, uint64_t{21}, uint64_t{30}, uint64_t{31}, uint64_t{40}, uint64_t{41}, UINT64_MAX}) {
            Require(index.CoveringSequence(key, before) == Model(markers, key, before),
                    "range boundary or read-sequence bound differs from model");
            const auto found = index.CoveringRange(key, before);
            Require(bool(found) == bool(Model(markers, key, before)), "range view presence differs from model");
            if (found) {
                Require(found->sequence == *Model(markers, key, before) &&
                        found->begin.compare(key) <= 0 && found->end.compare(key) > 0,
                        "range view returned the wrong interval or sequence");
                Require(std::any_of(markers.begin(), markers.end(), [&](const Marker& marker) {
                    return found->begin.compare(std::get<0>(marker)) == 0 &&
                           found->end.compare(std::get<1>(marker)) == 0 && found->sequence == std::get<2>(marker);
                }), "range view invented an endpoint");
            }
        }
    Require(index.CoveringSequence("", 1) == std::optional<uint64_t>{0},
            "sequence zero was treated as absence");
    Require(index.Covers("b", 19, 21) && !index.Covers("b", 20, 21) &&
            !index.Covers("b", 21, 21), "range covered a same-sequence or later point");
    const auto expected = index.CoveringSequence("b");
    for (auto& [begin, end, sequence] : markers) {
        begin.assign(2048, 'x'); end.assign(2048, 'y'); sequence = 999;
    }
    Require(index.CoveringSequence("b") == expected, "index retained borrowed endpoint bytes");
    Require(!index.Entry(index.size()), "out-of-bounds entry was exposed");
    auto moved = std::move(index);
    Require(index.empty() && !index.CoveringSequence("b") &&
            moved.CoveringSequence("b") == expected, "move did not transfer index ownership");
    index = std::move(moved);
    Require(moved.empty() && index.CoveringSequence("b") == expected, "move assignment lost coverage");
}

void Rejection() {
    axiom::RangeTombstoneIndex index;
    const std::vector<axiom::RangeTombstoneView> original{{"a", "z", 7}};
    Check(axiom::RangeTombstoneIndex::Build(original, SIZE_MAX, &index));
    const size_t bytes = index.RequestedBytes();
    Require(axiom::RangeTombstoneIndex::Build(original, bytes - 1, &index).IsBusy() &&
            index.CoveringSequence("b") == std::optional<uint64_t>{7},
            "memory rejection replaced an existing index");
    Check(axiom::RangeTombstoneIndex::Build(original, bytes, &index));
    for (const auto& bad : std::vector<axiom::RangeTombstoneView>{
            {"a", "a", 0}, {"z", "a", 0}, {"a", "b", axiom::kMaxRecordSequence + 1},
            {axiom::Slice(nullptr, 1), "b", 0}, {"a", axiom::Slice(nullptr, 1), 0}}) {
        Require(axiom::RangeTombstoneIndex::Build({bad}, SIZE_MAX, &index).IsInvalidArgument(),
                "invalid marker was accepted");
        Require(index.CoveringSequence("b") == std::optional<uint64_t>{7},
                "invalid marker replaced committed index contents");
    }
    Require(axiom::RangeTombstoneIndex::Build(original, SIZE_MAX, nullptr).IsInvalidArgument(),
            "missing output was accepted");
    reject_allocation.store(true);
    // Query itself must not allocate. Restore before Require can construct an error.
    const auto found = index.CoveringSequence("b");
    const auto interval = index.CoveringRange("b");
    reject_allocation.store(false);
    Require(found == std::optional<uint64_t>{7}, "allocation-free lookup failed");
    Require(interval && interval->begin.compare("a") == 0 && interval->end.compare("z") == 0 &&
            interval->sequence == 7, "allocation-free range view failed");
    Check(axiom::RangeTombstoneIndex::Build({}, sizeof(index), &index));
    Require(index.empty() && !index.CoveringSequence("b") && !index.Entry(0),
            "empty rebuild retained range coverage");
}

void RandomModel() {
    std::mt19937_64 random(47921);
    for (size_t round = 0; round < 30; ++round) {
        std::vector<Marker> markers;
        for (size_t i = 0; i < 300; ++i) {
            std::string a = Number(static_cast<uint32_t>(random() % 2048));
            std::string b = Number(static_cast<uint32_t>(random() % 2048));
            if (i % 7 == 0) a.clear();
            if (a == b) b.push_back('\0');
            if (b < a) std::swap(a, b);
            markers.emplace_back(std::move(a), std::move(b), random() % 500);
        }
        std::shuffle(markers.begin(), markers.end(), random);
        axiom::RangeTombstoneIndex index;
        Check(axiom::RangeTombstoneIndex::Build(Views(markers), SIZE_MAX, &index));
        for (size_t i = 0; i < 1000; ++i) {
            const std::string key = Number(static_cast<uint32_t>(random() % 2200));
            const uint64_t before = i % 5 == 0 ? UINT64_MAX : random() % 501;
            Require(index.CoveringSequence(key, before) == Model(markers, key, before),
                    "randomized interval coverage differs from model");
        }
    }
}

void NestedHistory() {
    constexpr uint32_t count = 4096;
    std::vector<Marker> markers;
    for (uint32_t i = 0; i < count; ++i)
        markers.emplace_back(Number(i), Number(count * 2 - i), i);
    axiom::RangeTombstoneIndex index;
    Check(axiom::RangeTombstoneIndex::Build(Views(markers), SIZE_MAX, &index));
    Require(index.RequestedBytes() <= sizeof(index) + count * 80,
            "nested overlaps expanded the index beyond a linear byte bound");
    const std::string center = Number(count);
    for (uint64_t before = 0; before <= count; ++before) {
        const auto expected = before ? std::optional<uint64_t>{before - 1} : std::nullopt;
        Require(index.CoveringSequence(center, before) == expected, "nested history lost an older bound");
    }
}
} // namespace

int main() {
    try {
        BoundariesAndOwnership();
        Rejection();
        RandomModel();
        NestedHistory();
        std::cout << "PASS interval coverage, historical bounds, ownership and linear memory\n";
    } catch (const std::exception& error) {
        reject_allocation.store(false);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
