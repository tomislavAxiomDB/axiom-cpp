#include "trl_map.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr size_t kValues = 16;
constexpr size_t kHashesPerValue = 512;

bool Contains(const std::vector<uint16_t>& values, uint16_t wanted) {
    return std::find(values.begin(), values.end(), wanted) != values.end();
}

}  // namespace

int main() {
    axiom::TRLMap map(uint64_t{1} << 14, 16, 4, 1, "", false);
    std::vector<uint16_t> values;
    std::vector<std::vector<uint64_t>> hashes_by_value;
    values.reserve(kValues);
    hashes_by_value.reserve(kValues);

    for (size_t value = 0; value < kValues; ++value) {
        const uint16_t route = static_cast<uint16_t>(value);
        values.push_back(route);
        map.NotifyBucketCreated(route);

        std::vector<uint64_t> hashes;
        hashes.reserve(kHashesPerValue);
        for (size_t i = 0; i < kHashesPerValue; ++i) {
            const uint64_t ordinal = value * kHashesPerValue + i + 1;
            hashes.push_back(ordinal * UINT64_C(0x9e3779b97f4a7c15));
        }
        map.PutHashBatch(hashes.data(), hashes.size(), route, std::string());
        hashes_by_value.push_back(std::move(hashes));
    }

    for (size_t value = 0; value < kValues; ++value) {
        for (size_t i = 0; i < kHashesPerValue; i += 31) {
            if (!Contains(map.GetByHash(hashes_by_value[value][i]),
                          static_cast<uint16_t>(value))) {
                std::cerr << "missing route before retirement: value=" << value
                          << " hash_index=" << i << '\n';
                return 1;
            }
        }
    }

    map.RemoveRoutesByHashBatchesIncremental(hashes_by_value, values);

    for (size_t value = 0; value < kValues; ++value) {
        for (uint64_t hash : hashes_by_value[value]) {
            if (Contains(map.GetByHash(hash), static_cast<uint16_t>(value))) {
                std::cerr << "route survived retirement: value=" << value
                          << '\n';
                return 1;
            }
        }
    }

    std::cout << "TRLMap 16-value provenance retirement test passed\n";
    return 0;
}
