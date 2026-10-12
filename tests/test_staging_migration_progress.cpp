// Independent routing growth must remove the dependency on a paced deep
// compaction. Owning another level never grants an optional I/O pacing escape.
#include "optional_compaction_io.h"
#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using Map = axiom::TRLMap;
using Gate = axiom::OptionalCompactionIo;
using Result = Map::RegenerationCapacityResult;
using namespace std::chrono_literals;

void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template<class Predicate> bool Until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    return predicate();
}
bool Has(Map& map, uint64_t hash, uint16_t value) {
    const auto found = map.GetByHash(hash);
    return std::find(found.begin(), found.end(), value) != found.end();
}
Map::LevelConfig Level(uint32_t bsp, uint32_t k, uint16_t value) {
    Map::LevelConfig cfg;
    cfg.bitSpacePower = bsp;
    cfg.lookaheadBits = k - bsp;
    cfg.valueBits = 1;
    cfg.valueMin = value;
    cfg.valueMax = value + 1;
    return cfg;
}

void Check() {
    constexpr size_t count = 2048;
    constexpr uint32_t target = 37, shallow = 0, deep = 1;
    const uint32_t fit = Map::MemoryOptimalBitSpacePower(2 * count, target);
    Map map(std::vector<Map::LevelConfig>{
        Level(fit - 1, target, 2), Level(fit - 1, target, 4)});
    map.SetInsertDeltaCap(0);
    std::mt19937_64 random(0x50524f4752455353ULL);
    std::vector<uint64_t> shallow_hashes(count), deep_hashes(count);
    for (auto* hashes : {&shallow_hashes, &deep_hashes}) {
        for (auto& hash : *hashes) hash = random();
        std::sort(hashes->begin(), hashes->end());
    }
    map.NotifyBucketCreated(2);
    map.PutHashBatch(shallow_hashes.data(), count, 2, "");
    map.NotifyBucketCreated(4);
    map.PutHashBatch(deep_hashes.data(), count, 4, "");
    map.MarkMergeTransition({deep}, {deep});
    map.NotifyBucketCreated(5);
    uint64_t deep_hold = 0;
    Require(map.PrepareLevelForActiveIncoming(deep, 2 * count, target, &deep_hold, 5) ==
                Result::kReady && deep_hold != 0,
            "deep owner fixture did not publish migration");

    std::atomic<bool> allow_io{false}, release_permits{false};
    Gate io([&]() -> Gate::Control {
        // Feedback may change in either direction. Migration ownership is
        // deliberately not an input to this pacing decision.
        return allow_io.load(std::memory_order_acquire)
            ? Gate::Control{1.0, std::nullopt} : Gate::Control{0.0, 0.0};
    });
    Gate::Capacity capacity(&io, 8192);
    std::atomic<bool> first_acquired{false}, second_acquired{false};
    std::future<void> first, second;
    struct Release {
        std::atomic<bool>& allow;
        std::atomic<bool>& finish;
        ~Release() {
            allow.store(true, std::memory_order_release);
            finish.store(true, std::memory_order_release);
        }
    } cleanup{allow_io, release_permits};
    auto request = [&](std::atomic<bool>& acquired) {
        auto permit = io.Acquire(4096);
        acquired.store(true, std::memory_order_release);
        while (!release_permits.load(std::memory_order_acquire))
            std::this_thread::yield();
    };
    first = std::async(std::launch::async, [&] { request(first_acquired); });
    Require(Until([&] { return io.GetStats().rate_waits != 0; }) &&
                !first_acquired.load(std::memory_order_acquire),
            "deep optional I/O did not reach its zero-rate wait boundary");

    // The gate is observably waiting before the required shallow claim.
    map.MarkMergeTransition({shallow}, {shallow});
    map.NotifyBucketCreated(3);
    uint64_t shallow_hold = 0;
    Require(map.PrepareLevelForActiveIncoming(shallow, 2 * count, target,
                &shallow_hold, 3) == Result::kReady && shallow_hold != 0 &&
                shallow_hold != deep_hold && map.StagingMigrationOwner(deep) == deep_hold,
            "required shallow growth depended on the paced deep owner");
    const uint64_t incoming = random();
    {
        auto freeze = map.AcquireSweepWidthFreeze();
        map.PutPublishedHashBatchWidthFrozen(&incoming, nullptr, 1, 1, 3, false, nullptr);
    }
    Require(map.ReleaseActiveIncomingMigration(shallow, shallow_hold),
            "shallow owner release failed");
    map.UnmarkMergeTransition({shallow}, {shallow});
    Require(map.SettleReleasedMigrationForSource(shallow) && Has(map, incoming, 3),
            "required shallow growth did not publish and settle independently");
    Require(map.StagingMigrationOwner(shallow) == 0 &&
                map.StagingMigrationOwner(deep) == deep_hold &&
                !map.SettleReleasedMigrationForSource(deep) &&
                !first_acquired.load(std::memory_order_acquire) &&
                io.GetStats().inflight == 0 && io.GetStats().byte_rate == 0.0,
            "independent growth bypassed optional pacing or drained its owner");

    // Only a real feedback change opens I/O. Two requests then overlap within
    // registered capacity, and releasing them returns all credit.
    allow_io.store(true, std::memory_order_release);
    Require(Until([&] { return first_acquired.load(std::memory_order_acquire); }),
            "dynamic pacing did not react to changed feedback");
    second = std::async(std::launch::async, [&] { request(second_acquired); });
    Require(Until([&] { return second_acquired.load(std::memory_order_acquire); }) &&
                io.GetStats().inflight == 8192 && !io.GetStats().byte_rate,
            "permitted I/O did not overlap within registered capacity");
    release_permits.store(true, std::memory_order_release);
    first.get();
    second.get();
    Require(io.GetStats().inflight == 0, "optional I/O credits did not drain");
    Require(map.ReleaseActiveIncomingMigration(deep, deep_hold), "deep owner release failed");
    map.UnmarkMergeTransition({deep}, {deep});
    Require(map.SettleReleasedMigrationForSource(deep), "deep owner did not settle");
    const auto memory = map.GetMemoryBreakdown();
    Require(!memory.migrating && memory.staging_entries == 0 &&
                memory.duplicate_entries == 0 &&
                memory.lazy_widen_drain_peak_bytes <= memory.lazy_widen_drain_limit_bytes,
            "migration retained duplicate routing state or exceeded its allowance");
    for (uint64_t hash : shallow_hashes)
        Require(Has(map, hash, 2), "shallow route lost");
    for (uint64_t hash : deep_hashes)
        Require(Has(map, hash, 4), "deep route lost");
}
}

int main() {
    try {
        Check();
        std::cout << "staging_migration_progress: independent growth, dynamic pacing, I/O overlap and routes OK\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
