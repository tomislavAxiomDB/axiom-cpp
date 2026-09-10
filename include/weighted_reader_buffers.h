#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace axiom::detail {

// Input spans are sorted, nonoverlapping physical metadata chunks. Count only
// their intersections: sparse SST slot gaps must not buy larger read buffers.
// This is an estimate for allocation policy, never a read/retirement boundary.
template <class Iterator>
uint64_t EstimateReaderPageWeight(Iterator begin, Iterator end,
                                 uint64_t first_page, uint64_t end_page) {
    if (end_page <= first_page) return 1;
    uint64_t pages = 0;
    auto chunk = std::lower_bound(begin, end, first_page,
        [](const auto& c, uint64_t page) { return c.end_page_index <= page; });
    for (; chunk != end && chunk->start_page_index < end_page; ++chunk) {
        const uint64_t lo = std::max(first_page, chunk->start_page_index);
        const uint64_t hi = std::min(end_page, chunk->end_page_index);
        if (hi <= lo) continue;
        if (hi - lo > UINT64_MAX - pages) return UINT64_MAX;
        pages += hi - lo;
    }
    return std::max<uint64_t>(1, pages);
}

// A cursor-count-bounded plan, never a key/page-count-sized workspace. Zero
// count means unsupported arguments; otherwise even a fallback is the exact
// previous uniform allocation. The caller reserves total_bytes (twice with
// prefetch) BEFORE opening any cursor and uses these same sizes in Open.
struct WeightedReaderBufferPlan {
    static constexpr size_t kMaxInputs = 64;
    static constexpr size_t kPageBytes = 4096;
    std::array<size_t, kMaxInputs> chunk_bytes{};
    size_t count = 0;
    size_t total_bytes = 0;
    bool weighted = false;
};

// Minimize the continuous refill model sum(input_pages[i] / buffer_pages[i])
// under the EXISTING uniform total, a one-page floor and the ordinary cursor
// maximum. The solution is clamp(lambda * sqrt(input_pages[i])). Round down
// to pages, then spend the fewer-than-count leftover pages on the greatest
// marginal reduction. Page rounding is a near-optimum, not a device model.
// Zero estimates still inspect at least one page to establish range exhaustion.
// Floating-point arithmetic chooses performance policy only: checked integer
// accounting below is the authority, and any ambiguity returns uniform.
inline void PlanWeightedReaderBuffersInPlace(
        const uint64_t* input_pages, size_t count,
        size_t uniform_chunk_bytes, size_t maximum_chunk_bytes,
        WeightedReaderBufferPlan& result) {
    using Plan = WeightedReaderBufferPlan;
    result.chunk_bytes.fill(0);
    result.count = 0;
    result.total_bytes = 0;
    result.weighted = false;
    if (count == 0 || count > Plan::kMaxInputs ||
        uniform_chunk_bytes < Plan::kPageBytes ||
        uniform_chunk_bytes % Plan::kPageBytes != 0 ||
        maximum_chunk_bytes < uniform_chunk_bytes ||
        maximum_chunk_bytes % Plan::kPageBytes != 0 ||
        count > std::numeric_limits<size_t>::max() / uniform_chunk_bytes)
        return;
    result.count = count;
    result.total_bytes = count * uniform_chunk_bytes;
    std::fill_n(result.chunk_bytes.begin(), count, uniform_chunk_bytes);
    if (input_pages == nullptr || count == 1 ||
        maximum_chunk_bytes == Plan::kPageBytes)
        return;

    const size_t total_pages = result.total_bytes / Plan::kPageBytes;
    const size_t maximum_pages = maximum_chunk_bytes / Plan::kPageBytes;
    const size_t uniform_pages = uniform_chunk_bytes / Plan::kPageBytes;
    std::array<long double, Plan::kMaxInputs> roots{};
    long double smallest_root = std::numeric_limits<long double>::max();
    for (size_t i = 0; i < count; ++i) {
        roots[i] = std::sqrt(static_cast<long double>(
            std::max<uint64_t>(1, input_pages[i])));
        smallest_root = std::min(smallest_root, roots[i]);
    }
    long double lo = 0;
    long double hi = static_cast<long double>(maximum_pages) / smallest_root;
    for (unsigned step = 0; step < 96; ++step) {
        const long double mid = lo + (hi - lo) / 2;
        long double sum = 0;
        for (size_t i = 0; i < count; ++i)
            sum += std::clamp(mid * roots[i], 1.0L,
                              static_cast<long double>(maximum_pages));
        if (sum <= static_cast<long double>(total_pages)) lo = mid;
        else hi = mid;
    }
    auto uniform_fallback = [&]() {
        std::fill_n(result.chunk_bytes.begin(), count, uniform_chunk_bytes);
        result.weighted = false;
    };
    size_t used_pages = 0;
    for (size_t i = 0; i < count; ++i) {
        const long double wanted = std::clamp(lo * roots[i], 1.0L,
            static_cast<long double>(maximum_pages));
        if (!std::isfinite(wanted)) return uniform_fallback();
        const size_t pages = static_cast<size_t>(wanted);
        if (pages == 0 || pages > maximum_pages ||
            pages > total_pages - used_pages)
            return uniform_fallback();
        result.chunk_bytes[i] = pages * Plan::kPageBytes;
        used_pages += pages;
    }
    // Exact integer equality is required even for enormous byte arguments.
    // Never turn numeric imprecision into a page-count-sized correction loop.
    if (total_pages - used_pages > count) return uniform_fallback();
    while (used_pages < total_pages) {
        size_t best = count;
        long double best_gain = -1;
        for (size_t i = 0; i < count; ++i) {
            const size_t pages = result.chunk_bytes[i] / Plan::kPageBytes;
            if (pages == maximum_pages) continue;
            const long double p = static_cast<long double>(pages);
            const long double gain =
                static_cast<long double>(std::max<uint64_t>(1, input_pages[i])) /
                (p * (p + 1));
            if (gain > best_gain) { best_gain = gain; best = i; }
        }
        if (best == count) return uniform_fallback();
        result.chunk_bytes[best] += Plan::kPageBytes;
        ++used_pages;
    }
    long double modeled_uniform = 0, modeled_weighted = 0;
    size_t exact_bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        const size_t bytes = result.chunk_bytes[i];
        if (bytes < Plan::kPageBytes || bytes > maximum_chunk_bytes ||
            bytes % Plan::kPageBytes != 0 || bytes > result.total_bytes - exact_bytes)
            return uniform_fallback();
        exact_bytes += bytes;
        const long double weight = static_cast<long double>(
            std::max<uint64_t>(1, input_pages[i]));
        modeled_uniform += weight / uniform_pages;
        modeled_weighted += weight / (bytes / Plan::kPageBytes);
        result.weighted = result.weighted || bytes != uniform_chunk_bytes;
    }
    if (exact_bytes != result.total_bytes || modeled_weighted > modeled_uniform)
        return uniform_fallback();
}

// Convenient value API for standalone callers/tests. Production uses InPlace
// above so its fixed control bound does not assume optional NRVO/copy elision.
inline WeightedReaderBufferPlan PlanWeightedReaderBuffers(
        const uint64_t* input_pages, size_t count,
        size_t uniform_chunk_bytes, size_t maximum_chunk_bytes) {
    WeightedReaderBufferPlan result;
    PlanWeightedReaderBuffersInPlace(input_pages, count, uniform_chunk_bytes,
                                     maximum_chunk_bytes, result);
    return result;
}

}  // namespace axiom::detail
