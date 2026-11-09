#include "trl_map.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <vector>

namespace {
thread_local bool track = false;
thread_local bool refuse = false;
thread_local size_t allocations = 0;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}
void* operator new(std::size_t bytes) {
    if (track) {
        ++allocations;
        if (refuse) throw std::bad_alloc();
    }
    if (void* result = std::malloc(bytes ? bytes : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using Map = axiom::TRLMap;
void Same(Map& map, uint64_t hash, uint32_t level = Map::kAllLevels) {
    const auto reference = map.GetByHashInLevel(hash, level);
    Map::ReadCandidates actual;
    // Replacing an existing result must not append to it, including on misses.
    actual.push_back(65535);
    map.GetByHashInto(hash, actual, level);
    Require(actual.size() == reference.size() &&
                std::equal(actual.begin(), actual.end(), reference.begin()),
            "inline routes changed order, multiplicity or visibility");
}
void Candidates() {
    Map::LevelConfig config;
    config.bitSpacePower = std::max(10u, axiom::kTrlSlotsPerChunkLog2);
    config.lookaheadBits = 8; config.valueBits = 6;
    config.valueMin = 0; config.valueMax = 63;
    Map map(std::vector<Map::LevelConfig>{config});
    map.SetInsertDeltaCap(0);
    uint64_t hash = 0;
    map.PutHashBatch(&hash, 1, 1);
    Same(map, hash);  // Warm this thread's existing RCU registration.
    for (uint16_t value = 2; value <= 8; ++value) {
        map.PutHashBatch(&hash, 1, value);
        Same(map, hash);
    }
    {
        Map::ReadCandidates actual;
        allocations = 0; track = true;
        map.GetByHashInto(hash, actual);
        track = false;
        Require(actual.size() == 8 && allocations == 0,
                "ordinary point routes still allocate result storage");
    }
    for (uint16_t value = 9; value <= 24; ++value) map.PutHashBatch(&hash, 1, value);
    Same(map, hash);
    Same(map, hash, 0); Same(map, hash, 1);
    Same(map, uint64_t{1} << 63);
    {
        Map::ReadCandidates actual;
        allocations = 0; track = refuse = true;
        bool failed = false;
        try { map.GetByHashInto(hash, actual); }
        catch (const std::bad_alloc&) { failed = true; }
        track = refuse = false;
        Require(failed && allocations > 0, "spill allocation refusal was not exercised");
    }
    Same(map, hash);  // A failed spill must release the chunk lock and pin.
    map.SetValueReadSuppressed(3, true); Same(map, hash);
    map.SetValueReadSuppressed(3, false); Same(map, hash);
    // Pending delta routes retain their precedence and any duplicate results.
    map.SetInsertDeltaCap(64);
    const uint8_t key[] = {0, 1, 2, 3};
    map.Put(key, sizeof key, 31);
    map.Put(key, sizeof key, 32);
    const auto reference = map.Get(key, sizeof key);
    Map::ReadCandidates actual;
    map.GetInto(key, sizeof key, actual);
    Require(actual.size() == reference.size() &&
                std::equal(actual.begin(), actual.end(), reference.begin()),
            "key hashing or delta-first route order changed");
}
}
int main() {
    try {
        Candidates();
        std::cout << "PASS inline routes: zero common-case allocations, full spill, order, visibility and unwind\n";
        return 0;
    } catch (const std::exception& error) {
        track = refuse = false;
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
