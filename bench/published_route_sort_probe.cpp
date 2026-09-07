// CPU-only same-binary kernel comparison; no engine/disk performance claim.
// Each arm receives identical hashes and provenance, allocated before timing.
#include "published_route_sort.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

int main() {
    using Clock = std::chrono::steady_clock;
    for (size_t n : {65536u, 262144u, 691000u}) {
        for (unsigned prefix_bits : {0u, 7u, 11u}) {
            for (size_t width : {0u, 1u, 9u}) {
                std::mt19937_64 rng(9283765 + n + prefix_bits);
                std::vector<uint64_t> original(n), hashes(n);
                std::vector<uint8_t> original_masks(n * width), masks(n * width);
                for (auto& hash : original) hash = rng() >> prefix_bits;
                for (auto& mask : original_masks) mask = static_cast<uint8_t>(rng());
                // Alternate arm order to expose drift; five samples per arm.
                std::array<std::array<double, 5>, 2> samples{};
                for (size_t repetition = 0; repetition < 5; ++repetition) {
                    for (size_t turn = 0; turn < 2; ++turn) {
                        const size_t arm = turn ^ (repetition & 1);
                        std::copy(original.begin(), original.end(), hashes.begin());
                        std::copy(original_masks.begin(), original_masks.end(), masks.begin());
                        const auto begin = Clock::now();
                        axiom::detail::SortPublishedRecordsInPlace(
                            hashes.data(), width ? masks.data() : nullptr,
                            n, width, arm != 0);
                        samples[arm][repetition] =
                            std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                        if (!std::is_sorted(hashes.begin(), hashes.end())) return 1;
                    }
                }
                for (auto& arm : samples) std::sort(arm.begin(), arm.end());
                std::printf("n=%zu prefix_bits=%u mask_bytes=%zu legacy_median_ms=%.4f leaf_median_ms=%.4f speedup=%.3f legacy_range_ms=%.4f..%.4f leaf_range_ms=%.4f..%.4f scratch_bytes=%llu\n",
                    n, prefix_bits, width, samples[0][2], samples[1][2],
                    samples[0][2] / samples[1][2], samples[0][0], samples[0][4],
                    samples[1][0], samples[1][4],
                    static_cast<unsigned long long>(axiom::detail::kPublishedRadixFixedScratchBytes));
                std::fflush(stdout);
            }
        }
    }
}
