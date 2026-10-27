#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

bool HasValue(const std::vector<uint16_t>& candidates, uint16_t value) {
    return std::find(candidates.begin(), candidates.end(), value) !=
           candidates.end();
}

uint64_t FnvHash(uint64_t value) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= value & 0xffu;
        hash *= UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}

std::array<uint8_t, 8> YcsbKey(uint64_t logical_key) {
    uint64_t value = FnvHash(logical_key);
    std::array<uint8_t, 8> key{};
    for (size_t i = key.size(); i-- > 0;) {
        key[i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return key;
}

}  // namespace

int main() {
    auto production_levels = [] {
        std::vector<axiom::TRLMap::LevelConfig> levels;
        for (uint16_t base = 0; base < 32; base += 8) {
            axiom::TRLMap::LevelConfig cfg;
            cfg.bitSpacePower = 20;
            cfg.lookaheadBits = 13;
            cfg.valueBits = 3;
            cfg.valueMin = base;
            cfg.valueMax = static_cast<uint16_t>(base + 7);
            levels.push_back(cfg);
        }
        // Geometry immediately before workload D's first failing L3 widen.
        levels[0].bitSpacePower = 23;
        levels[0].lookaheadBits = 10;
        levels[1].bitSpacePower = 22;
        levels[1].lookaheadBits = 11;
        levels[2].bitSpacePower = 23;
        levels[2].lookaheadBits = 10;
        return levels;
    };

    // Readers race acknowledged flush-sized batch publication and the same
    // governor split that coincided with the workload-D failures. A completed
    // batch is immutable/visible and may never lose its route during migration.
    {
        axiom::TRLMap race_map(production_levels());
        race_map.SetInsertDeltaCap(0);
        race_map.StartLevelLoadWorkers(0.785, std::chrono::milliseconds(1));

        // The production milestones were 1,236,864 / 2,473,728 / 4,927,168:
        // one 618,432-route flush per bucket, with the first migration after
        // values 24 and 25 were published.  The previous test spread the same
        // cardinality across all eight values in a level at base slot zero,
        // which was not the failing topology.
        constexpr size_t kBatchRoutes = 618432;
        constexpr size_t kBatches = 2;
        std::vector<std::vector<uint64_t>> batches(kBatches);
        std::mt19937_64 race_rng(20260822);
        for (auto& batch : batches) {
            batch.reserve(kBatchRoutes);
            for (size_t i = 0; i < kBatchRoutes; ++i)
                batch.push_back(race_rng());
        }

        std::atomic<size_t> published_batches{0};
        std::atomic<bool> stop_readers{false};
        std::atomic<uint64_t> race_missing{0};
        std::vector<std::thread> readers;
        for (size_t reader = 0; reader < 8; ++reader) {
            readers.emplace_back([&, reader]() {
                std::mt19937_64 rr(9000 + reader);
                while (!stop_readers.load(std::memory_order_acquire)) {
                    const size_t published = published_batches.load(
                        std::memory_order_acquire);
                    if (published == 0) continue;
                    const size_t bi = rr() % published;
                    const uint64_t hash = batches[bi][rr() % kBatchRoutes];
                    const uint16_t value = static_cast<uint16_t>(24 + bi);
                    if (!HasValue(race_map.GetByHash(hash), value))
                        race_missing.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (size_t bi = 0; bi < kBatches; ++bi) {
            const uint16_t value = static_cast<uint16_t>(24 + bi);
            race_map.NotifyBucketCreated(value);
            race_map.PutHashBatch(batches[bi].data(), batches[bi].size(),
                                  value, std::string());
            published_batches.store(bi + 1, std::memory_order_release);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        stop_readers.store(true, std::memory_order_release);
        for (auto& reader : readers) reader.join();
        race_map.StopLevelLoadWorkers();
        if (race_missing.load(std::memory_order_relaxed) != 0) {
            std::cerr << "routes missing while racing widen: "
                      << race_missing.load(std::memory_order_relaxed) << '\n';
            return 1;
        }
        // Sampling covers the live publication window; exhaustively scanning
        // the acknowledged cohort afterwards catches a sparse but permanent
        // loss such as the one observed by workload D.
        uint64_t post_race_missing = 0;
        for (size_t bi = 0; bi < kBatches; ++bi) {
            const uint16_t value = static_cast<uint16_t>(24 + bi);
            for (uint64_t hash : batches[bi]) {
                if (!HasValue(race_map.GetByHash(hash), value))
                    ++post_race_missing;
            }
        }
        if (post_race_missing != 0) {
            std::cerr << "routes missing after raced widen: "
                      << post_race_missing << '\n';
            return 1;
        }
    }

    // Production L0 generation 3 at the first workload-D failure: 1,236,864
    // routes in the first two bucket ids, followed by the governor's
    // 20/13 -> 21/12 split-repack at a nonzero global base slot.
    axiom::TRLMap map(production_levels());
    map.SetInsertDeltaCap(0);

    constexpr size_t kPerValue = 618432;
    std::vector<std::vector<uint64_t>> hashes(2);
    constexpr uint64_t kWorkloadDLevel3Begin = 413817216;
    for (size_t vi = 0; vi < hashes.size(); ++vi) {
        const uint16_t value = static_cast<uint16_t>(24 + vi);
        map.NotifyBucketCreated(value);
        hashes[vi].reserve(kPerValue);
        for (size_t i = 0; i < kPerValue; ++i) {
            const auto key = YcsbKey(kWorkloadDLevel3Begin +
                                     vi * kPerValue + i);
            hashes[vi].push_back(map.HashOfKey(key.data(), key.size()));
        }
        map.PutHashBatch(hashes[vi].data(), hashes[vi].size(), value,
                         std::string());
    }

    // The historical population now fits the revised slot-cost bound. Force
    // the same one-bit split using that bound without changing engine policy.
    const auto before = map.GetLevelLayout()[3].cfg;
    const uint64_t projected = std::max<uint64_t>(kPerValue * hashes.size(),
        static_cast<uint64_t>(static_cast<double>(uint64_t{1} << before.bitSpacePower) *
            axiom::TRLMap::kMemoryOptimalMaxFill) + 1u);
    if (!map.EnsureLevelCapacity(3, projected)) {
        std::cerr << "failed to reproduce the production quotient widen\n";
        return 1;
    }
    const auto layout = map.GetLevelLayout();
    if (layout.size() != 4 || layout[3].cfg.bitSpacePower != 21 ||
        layout[3].cfg.lookaheadBits != 12) {
        std::cerr << "unexpected post-widen geometry\n";
        return 1;
    }

    uint64_t missing = 0;
    for (size_t vi = 0; vi < hashes.size(); ++vi) {
        const uint16_t value = static_cast<uint16_t>(24 + vi);
        for (uint64_t hash : hashes[vi]) {
            if (!HasValue(map.GetByHash(hash), value)) ++missing;
        }
    }
    if (missing != 0) {
        std::cerr << "batch routes missing after widen: " << missing << '\n';
        return 1;
    }
    std::cout << "TRLMap batch-widen route test passed\n";
    return 0;
}
