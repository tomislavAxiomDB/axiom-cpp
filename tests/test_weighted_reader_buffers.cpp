#include "weighted_reader_buffers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <random>

namespace {
thread_local bool tracking_allocations = false;
thread_local size_t allocations = 0;
void* Allocate(size_t n, size_t alignment = 0) {
    if (tracking_allocations) ++allocations;
    void* p = nullptr;
    if (alignment) {
        if (posix_memalign(&p, alignment, std::max(n, size_t{1}))) p = nullptr;
    } else p = std::malloc(std::max(n, size_t{1}));
    if (!p) throw std::bad_alloc();
    return p;
}
}  // namespace
void* operator new(size_t n) { return Allocate(n); }
void* operator new[](size_t n) { return Allocate(n); }
void* operator new(size_t n, std::align_val_t a) { return Allocate(n, size_t(a)); }
void* operator new[](size_t n, std::align_val_t a) { return Allocate(n, size_t(a)); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { std::free(p); }

namespace {
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #condition); \
    std::abort(); \
} } while (false)
using Plan = axiom::detail::WeightedReaderBufferPlan;
constexpr size_t kPage = Plan::kPageBytes;
using Weights = std::array<uint64_t, Plan::kMaxInputs>;
size_t checks = 0;

Plan Make(const uint64_t* weights, size_t count, size_t uniform, size_t maximum) {
    allocations = 0;
    tracking_allocations = true;
    const auto result = axiom::detail::PlanWeightedReaderBuffers(
        weights, count, uniform, maximum);
    tracking_allocations = false;
    CHECK(allocations == 0);
    ++checks;
    return result;
}

long double Model(const Weights& weights, const Plan& plan) {
    long double cost = 0;
    for (size_t i = 0; i < plan.count; ++i)
        cost += static_cast<long double>(std::max<uint64_t>(1, weights[i])) /
                (plan.chunk_bytes[i] / kPage);
    return cost;
}

Plan CheckValid(const Weights& weights, size_t count, size_t uniform, size_t maximum) {
    const auto before = weights;
    const Plan plan = Make(weights.data(), count, uniform, maximum);
    CHECK(weights == before);
    CHECK(plan.count == count);
    CHECK(plan.total_bytes == count * uniform);
    size_t total = 0;
    bool differs = false;
    long double uniform_cost = 0;
    for (size_t i = 0; i < count; ++i) {
        const size_t bytes = plan.chunk_bytes[i];
        CHECK(bytes >= kPage && bytes <= maximum && bytes % kPage == 0);
        CHECK(bytes <= plan.total_bytes - total);
        total += bytes;
        differs = differs || bytes != uniform;
        uniform_cost += static_cast<long double>(std::max<uint64_t>(1, weights[i])) /
                        (uniform / kPage);
    }
    CHECK(total == plan.total_bytes);
    CHECK(plan.weighted == differs);
    CHECK(Model(weights, plan) <= uniform_cost * (1 + 1e-15L));
    for (size_t i = count; i < plan.chunk_bytes.size(); ++i)
        CHECK(plan.chunk_bytes[i] == 0);
    return plan;
}

void CheckInvalid() {
    Weights weights{};
    const auto invalid = [&](const uint64_t* w, size_t n, size_t u, size_t m) {
        const auto plan = Make(w, n, u, m);
        CHECK(plan.count == 0 && plan.total_bytes == 0 && !plan.weighted);
        for (const auto bytes : plan.chunk_bytes) CHECK(bytes == 0);
    };
    invalid(nullptr, 0, kPage, kPage);
    invalid(weights.data(), 65, kPage, kPage);
    invalid(weights.data(), 2, 0, kPage);
    invalid(weights.data(), 2, kPage - 1, kPage);
    invalid(weights.data(), 2, kPage + 1, kPage * 2);
    invalid(weights.data(), 2, kPage * 2, kPage);
    invalid(weights.data(), 2, kPage, kPage + 1);
    const size_t huge = std::numeric_limits<size_t>::max() / kPage * kPage;
    invalid(weights.data(), 2, huge, huge);  // Multiplication must not wrap.
    invalid(weights.data(), std::numeric_limits<size_t>::max(), kPage, kPage);
    const auto no_estimate = Make(nullptr, 15, 136 * kPage, 256 * kPage);
    CHECK(no_estimate.count == 15 && !no_estimate.weighted);
    CHECK(no_estimate.total_bytes == 15 * 136 * kPage);
    for (size_t i = 0; i < 15; ++i) CHECK(no_estimate.chunk_bytes[i] == 136 * kPage);
}

void CheckSkew() {
    Weights weights{};
    std::fill_n(weights.begin(), 7, uint64_t{8});
    std::fill_n(weights.begin() + 7, 8, uint64_t{1});
    const auto plan = CheckValid(weights, 15, 557056, 1048576);
    CHECK(plan.weighted);
    CHECK(plan.total_bytes == 15 * size_t{557056});
    const long double old_cost = 64.0L / 136;
    const long double gain = 1 - Model(weights, plan) / old_cost;
    CHECK(gain >= 0.19L);
    for (size_t i = 0; i < 7; ++i)
        CHECK(plan.chunk_bytes[i] > plan.chunk_bytes[7]);
    std::printf("15-reader modeled refill reduction %.6Lf%%; not a DB throughput claim\n",
                100 * gain);
}

void CheckInPlaceReuse() {
    Weights weights{};
    std::fill_n(weights.begin(), 7, uint64_t{8});
    std::fill_n(weights.begin() + 7, 8, uint64_t{1});
    Plan reused;
    reused.chunk_bytes.fill(std::numeric_limits<size_t>::max());
    reused.count = 64;
    reused.total_bytes = std::numeric_limits<size_t>::max();
    reused.weighted = true;
    const auto overwrite = [&](const uint64_t* estimates, size_t count,
                               size_t uniform, size_t maximum) {
        const auto expected = Make(estimates, count, uniform, maximum);
        allocations = 0;
        tracking_allocations = true;
        axiom::detail::PlanWeightedReaderBuffersInPlace(
            estimates, count, uniform, maximum, reused);
        tracking_allocations = false;
        CHECK(allocations == 0);
        CHECK(reused.chunk_bytes == expected.chunk_bytes);
        CHECK(reused.count == expected.count);
        CHECK(reused.total_bytes == expected.total_bytes);
        CHECK(reused.weighted == expected.weighted);
        ++checks;
    };
    overwrite(weights.data(), 15, 136 * kPage, 256 * kPage);
    CHECK(reused.weighted);
    overwrite(weights.data(), 65, kPage, kPage);  // Old weighted -> invalid.
    CHECK(reused.count == 0);
    overwrite(weights.data(), 15, 136 * kPage, 256 * kPage);  // Invalid -> weighted.
    CHECK(reused.weighted);
    overwrite(nullptr, 2, 17 * kPage, 256 * kPage);  // Clear old tail slots.
    CHECK(!reused.weighted && reused.count == 2);
    overwrite(weights.data(), 1, kPage, kPage);
    overwrite(nullptr, 0, kPage, kPage);
}

void CheckSparsePageWeights() {
    struct Span { uint64_t start_page_index, end_page_index; };
    const std::array<Span, 4> spans{{{2, 6}, {10, 14}, {100, 110},
                                   {UINT64_MAX - 5, UINT64_MAX}}};
    const auto check = [&](auto begin, auto end, uint64_t first, uint64_t last,
                           uint64_t expected) {
        allocations = 0;
        tracking_allocations = true;
        const auto actual = axiom::detail::EstimateReaderPageWeight(begin, end, first, last);
        tracking_allocations = false;
        CHECK(allocations == 0);
        CHECK(actual == expected);
        ++checks;
    };
    check(spans.begin(), spans.end(), 0, UINT64_MAX, 23);
    check(spans.begin(), spans.end(), 4, 12, 4);  // Two clipped spans, not their gap.
    check(spans.begin(), spans.end(), 5, 12, 3);
    check(spans.begin(), spans.end(), 6, 10, 1);  // Adjacent half-open boundaries.
    check(spans.begin(), spans.end(), 0, 100, 8);
    check(spans.begin(), spans.end(), 100, 109, 9);
    check(spans.begin(), spans.end(), 110, UINT64_MAX - 5, 1);
    check(spans.begin(), spans.end(), UINT64_MAX - 3, UINT64_MAX, 3);
    check(spans.begin(), spans.end(), UINT64_MAX, UINT64_MAX, 1);
    check(spans.begin(), spans.end(), UINT64_MAX, 0, 1);
    check(spans.begin(), spans.begin(), 0, UINT64_MAX, 1);
    const std::array<Span, 2> full{{{0, UINT64_MAX / 2},
                                   {UINT64_MAX / 2, UINT64_MAX}}};
    check(full.begin(), full.end(), 0, UINT64_MAX, UINT64_MAX);
    // Independent page-membership reference over a tiny exhaustive domain.
    for (uint64_t first = 0; first <= 20; ++first) {
        for (uint64_t last = 0; last <= 20; ++last) {
            uint64_t present = 0;
            for (uint64_t page = first; page < last; ++page)
                for (const auto& span : spans)
                    if (span.start_page_index <= page && page < span.end_page_index)
                        ++present;
            check(spans.begin(), spans.end(), first, last, std::max<uint64_t>(1, present));
        }
    }
}

void CheckProperties() {
    std::mt19937_64 random(0x71953b0ae468ULL);
    for (const size_t count : {1u, 2u, 7u, 8u, 15u, 16u, 31u, 63u, 64u}) {
        for (unsigned pattern = 0; pattern < 8; ++pattern) {
            Weights weights{};
            for (size_t i = 0; i < count; ++i) {
                switch (pattern) {
                    case 0: weights[i] = 0; break;
                    case 1: weights[i] = 1; break;
                    case 2: weights[i] = UINT64_MAX; break;
                    case 3: weights[i] = i ? 0 : UINT64_MAX; break;
                    case 4: weights[i] = uint64_t{1} << (i % 64); break;
                    case 5: weights[i] = random() % 17; break;
                    case 6: weights[i] = random(); break;
                    default: weights[i] = count - i; break;
                }
            }
            for (const size_t uniform_pages : {1u, 2u, 17u, 136u, 255u, 256u}) {
                const auto plan = CheckValid(weights, count, uniform_pages * kPage, 256 * kPage);
                if (pattern <= 2 || count == 1 || uniform_pages == 1 || uniform_pages == 256)
                    CHECK(!plan.weighted);
                const auto saturated = CheckValid(weights, count, uniform_pages * kPage,
                                                   uniform_pages * kPage);
                CHECK(!saturated.weighted);
                for (unsigned permutation = 0; permutation < 3; ++permutation) {
                    auto shuffled = weights;
                    std::shuffle(shuffled.begin(), shuffled.begin() + count, random);
                    const auto other = CheckValid(shuffled, count, uniform_pages * kPage,
                                                  256 * kPage);
                    // Equal marginal gains can award a page to a different
                    // equal-weight cursor. Compare objective and total, not
                    // exact slot assignment or a stable tie permutation.
                    const long double cost = Model(weights, plan);
                    CHECK(std::fabs(Model(shuffled, other) - cost) <=
                          std::max(1.0L, cost) * 1e-12L);
                }
            }
        }
    }
    // Valid but extremely large byte arguments must preserve exact integer
    // accounting, whether water filling succeeds or returns uniform.
    Weights extreme{};
    extreme[0] = UINT64_MAX;
    extreme[1] = 0;
    const size_t largest = std::numeric_limits<size_t>::max() / kPage * kPage;
    const size_t uniform = (largest / 2) / kPage * kPage;
    CheckValid(extreme, 2, uniform, largest);
    for (unsigned trial = 0; trial < 1024; ++trial) {
        Weights weights{};
        const size_t count = 1 + random() % weights.size();
        const size_t maximum = 1 + random() % 1024;
        const size_t uniform_pages = 1 + random() % maximum;
        for (size_t i = 0; i < count; ++i) weights[i] = random() % (1 + random() % 1000000);
        CheckValid(weights, count, uniform_pages * kPage, maximum * kPage);
    }
}
}  // namespace

int main() {
    static_assert(Plan::kMaxInputs == 64 && Plan::kPageBytes == 4096);
    static_assert(sizeof(Plan) <= 1024, "Plan must be bounded by cursor count");
    CheckInvalid();
    CheckSkew();
    CheckInPlaceReuse();
    CheckSparsePageWeights();
    CheckProperties();
    std::printf("weighted reader buffers: %zu allocation-free planning checks passed\n", checks);
}
