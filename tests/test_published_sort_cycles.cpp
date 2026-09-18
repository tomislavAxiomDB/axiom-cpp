#include "published_route_sort.h"
#include "support/published_route_sort_v38.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
template <size_t Width>
void Check(size_t n, unsigned prefix, uint64_t seed, bool require_less_work) {
    struct Record {
        uint64_t hash;
        std::array<uint8_t, Width> mask;
        bool operator<(const Record& other) const {
            return hash < other.hash || (hash == other.hash && mask < other.mask);
        }
        bool operator==(const Record& other) const {
            return hash == other.hash && mask == other.mask;
        }
    };
    constexpr uint64_t kGuard = UINT64_C(0xfedcab9876543210);
    std::mt19937_64 rng(seed);
    std::vector<uint64_t> hashes(n + 2, kGuard);
    std::vector<uint8_t> masks(n * Width + 2, 0xe7);
    std::vector<Record> expected(n), actual(n);
    for (size_t i = 0; i < n; ++i) {
        uint64_t hash = prefix == 64 ? 0 : rng() >> prefix;
        // Retain real duplicate hashes with DIFFERENT masks in every case.
        if (i > 0 && i % 17 == 0) hash = hashes[i];
        hashes[i + 1] = expected[i].hash = hash;
        for (size_t b = 0; b < Width; ++b)
            masks[1 + i * Width + b] = expected[i].mask[b] = uint8_t(rng());
    }
    auto old_hashes = hashes;
    auto old_masks = masks;
    v38_sort_reference::Work before;
    axiom::detail::PublishedSortWork after;
    v38_sort_reference::SortPublishedRecordsInPlace<true>(
        old_hashes.data() + 1, Width ? old_masks.data() + 1 : nullptr,
        n, Width, true, prefix, &before);
    axiom::detail::SortPublishedRecordsByCycles<Width, true>(
        hashes.data() + 1, Width ? masks.data() + 1 : nullptr, n, prefix, &after);
    std::sort(expected.begin(), expected.end());
    auto validate = [&](const auto& h, const auto& m) {
        if (h.front() != kGuard || h.back() != kGuard ||
            m.front() != 0xe7 || m.back() != 0xe7 ||
            !std::is_sorted(h.begin() + 1, h.end() - 1))
            throw std::runtime_error("sort order/guard corruption");
        for (size_t i = 0; i < n; ++i) {
            actual[i].hash = h[i + 1];
            for (size_t b = 0; b < Width; ++b) actual[i].mask[b] = m[1 + i * Width + b];
        }
        std::sort(actual.begin(), actual.end());
        if (actual != expected) throw std::runtime_error("coupled multiset changed");
    };
    validate(old_hashes, old_masks);
    validate(hashes, masks);
    if (require_less_work) {
        if (after.array_record_writes >= before.array_record_writes)
            throw std::runtime_error("random fixture did not reduce external array writes");
        std::cout << "n=" << n << " mask_bytes=" << Width << " prefix=" << prefix
                  << " array_record_writes=" << before.array_record_writes << "->"
                  << after.array_record_writes << " cycles=" << after.permutation_cycles
                  << " local_leaf_comparisons=" << after.leaf_comparisons << '\n';
    }
}

template <size_t Width>
void Edges() {
    for (size_t n : {0u, 1u, 2u, 31u, 32u, 33u, 257u, 4097u})
        for (unsigned prefix : {0u, 6u, 9u, 24u, 56u, 63u, 64u})
            Check<Width>(n, prefix, 9317 + n + prefix, false);
}
}  // namespace

int main() {
    try {
        Edges<0>(); Edges<1>(); Edges<2>(); Edges<4>(); Edges<8>();
        Check<1>(1048576, 9, 8723401, true);
        Check<2>(524288, 9, 8723402, true);
        Check<8>(65536, 6, 8723403, true);
        // No shared sorter state or worker reservation. Hold one caller before
        // execution and require every independent caller to finish first.
        std::promise<void> release;
        auto gate = release.get_future().share();
        auto held = std::async(std::launch::async, [gate] {
            gate.wait();
            Check<1>(32768, 9, 31415, false);
        });
        struct ReleaseGuard {
            std::promise<void>& promise;
            bool released = false;
            ~ReleaseGuard() { if (!released) promise.set_value(); }
        } release_guard{release};
        std::vector<std::future<void>> independent;
        for (uint64_t i = 0; i < 7; ++i)
            independent.push_back(std::async(std::launch::async, [i] {
                Check<1>(32768, 9, 31416 + i, false);
            }));
        bool finished = true;
        for (auto& worker : independent)
            finished &= worker.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        const bool still_held = held.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        // Always release before reporting a test failure, so futures can join.
        release.set_value();
        release_guard.released = true;
        for (auto& worker : independent) worker.get();
        held.get();
        if (!finished || !still_held) throw std::runtime_error("independent execution failed");
        std::cout << "cycle sort work, exact provenance, guards and independent instances: PASS\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
