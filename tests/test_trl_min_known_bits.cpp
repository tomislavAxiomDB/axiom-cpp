#include "trl_map.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {
axiom::TRLMap::LevelConfig Config() {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = 14;
    cfg.lookaheadBits = 8;
    cfg.valueBits = 2;
    cfg.valueMin = 0;
    cfg.valueMax = 3;
    return cfg;
}

bool CheckLiveSubsets() {
    std::mt19937_64 rng(0x4b4e4f574e424954ULL);
    for (unsigned mask = 0; mask < 16; ++mask) {
        for (unsigned trial = 0; trial < 8; ++trial) {
            const auto cfg = Config();
            axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
            map.SetInsertDeltaCap(0);
            uint32_t expected = 64;
            for (uint16_t value = 0; value < 4; ++value) {
                const uint32_t width = trial == 0 ? value : rng() % 9;
                map.NotifyBucketCreatedCapped(value, cfg.bitSpacePower + width);
                if ((mask & (1u << value)) == 0) continue;
                // Both ends of the chunk directory; the absent lowest-width
                // value must never be mistaken for a live route.
                uint64_t hashes[] = {rng(), UINT64_MAX - value, value};
                map.PutHashBatch(hashes, 3, value, std::string());
                expected = std::min<uint32_t>(expected, cfg.bitSpacePower + width);
            }
            if (mask == 0) expected = 0;
            const uint32_t actual = map.MinLiveKnownBits(0);
            if (actual != expected || map.MinLiveKnownBits(1) != 0) {
                std::cerr << "live-width minimum mismatch mask=" << mask
                          << " trial=" << trial << " expected=" << expected
                          << " actual=" << actual << '\n';
                return false;
            }
        }
    }
    return true;
}

bool Benchmark() {
    auto cfg = Config();
    cfg.bitSpacePower = 24;
    cfg.lookaheadBits = 12;
    cfg.valueBits = 0;
    cfg.valueMax = 0;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);
    std::vector<uint64_t> hashes(2'000'000);
    std::mt19937_64 rng(19);
    for (auto& hash : hashes) hash = rng();
    map.PutHashBatch(hashes.data(), hashes.size(), 0, std::string());
    if (map.MinLiveKnownBits(0) != 36) return false;
    const auto begin = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 8; ++i)
        if (map.MinLiveKnownBits(0) != 36) return false;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - begin).count();
    std::cout << "known-bits probe routes=" << hashes.size()
              << " calls=8 elapsed_ns=" << ns << '\n';
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (!CheckLiveSubsets()) return 1;
    if (argc == 2 && std::string(argv[1]) == "--benchmark" && !Benchmark()) return 1;
    std::cout << "Live known-bit minimum tests passed\n";
}
