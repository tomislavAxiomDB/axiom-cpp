// Required growth on one routing level must not wait for a paced migration
// on another level to earn credits from the writes that growth is blocking.
// Hold actual staging ownership and outstanding I/O permits; prove exact-owner
// progress, isolation from unrelated work, and expiry across reincarnations.
#include "database.h"
#include "optional_compaction_io.h"
#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct StagingMigrationProgressTestPeer {
    static void Install(Database& db, std::unique_ptr<TRLMap> map) {
        // All database workers have joined; the fixture's map is controlled
        // solely by this test. The methods under test do not need tier state.
        db.trl_map_ = std::move(map);
    }
    static TRLMap& Map(Database& db) { return *db.trl_map_; }
    static void RequiredWait(Database& db) { db.NoteRequiredStagingWait(1, "test-growth"); }
    static bool NeedsProgress(Database& db, uint32_t level) {
        return db.RequiredStagingMigrationProgress(level);
    }
};
}

namespace {
using Gate = axiom::OptionalCompactionIo;
using Peer = axiom::StagingMigrationProgressTestPeer;
using Result = axiom::TRLMap::RegenerationCapacityResult;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class Predicate> bool Until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return predicate();
}
struct Directory {
    std::filesystem::path path;
    Directory() {
        std::string name = (std::filesystem::temp_directory_path() / "axiom-staging-progress.XXXXXX").string();
        Require(::mkdtemp(name.data()) != nullptr, "fixture directory"); path = name;
    }
    ~Directory() { std::filesystem::remove_all(path); }
};
axiom::DatabaseConfig Config(const std::filesystem::path& dir) {
    axiom::DatabaseConfig c;
    c.data_directory = dir.string(); c.disable_wal = true;
    c.size_tiered = true; c.fixed_run_size = true;
    c.k_l0 = 4; c.k_general = 4; c.l0_max_generations = 4;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 1u << 20; c.memtable_pipeline_budget_bytes = 8u << 20;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1; c.merge_partitions = 1;
    c.trlmap_bit_space_power = 16; c.trlmap_lookahead_bits = 8;
    c.trlmap_governor_fpr = 0; c.malloc_trim_interval_ms = 0; c.fold_idle_ms = 0;
    return c;
}
axiom::TRLMap::LevelConfig Level(uint32_t bsp, uint32_t k, uint16_t value) {
    axiom::TRLMap::LevelConfig c;
    c.bitSpacePower = bsp; c.lookaheadBits = k - bsp;
    c.valueBits = 1; c.valueMin = value; c.valueMax = value + 1; return c;
}
void Check() {
    Directory dir;
    axiom::Database db(Config(dir.path)); db.Shutdown();
    constexpr size_t count = 2048;
    constexpr uint32_t target = 37, tier = 0, bottom = 1;
    const uint32_t fit = axiom::TRLMap::MemoryOptimalBitSpacePower(2 * count, target);
    Peer::Install(db, std::make_unique<axiom::TRLMap>(std::vector<axiom::TRLMap::LevelConfig>{
        Level(fit, target, 2), Level(fit - 1, target, 4)}));
    auto& map = Peer::Map(db); map.SetInsertDeltaCap(0);
    std::mt19937_64 random(0x50524f4752455353ULL);
    std::vector<uint64_t> tier_hashes(count), bottom_hashes(count);
    for (auto* hashes : {&tier_hashes, &bottom_hashes}) {
        for (auto& hash : *hashes) hash = random(); std::sort(hashes->begin(), hashes->end());
    }
    map.NotifyBucketCreated(2); map.PutHashBatch(tier_hashes.data(), count, 2, "");
    map.NotifyBucketCreated(4); map.PutHashBatch(bottom_hashes.data(), count, 4, "");
    Peer::RequiredWait(db); // No owner: cannot promote any work.
    Require(!Peer::NeedsProgress(db, bottom), "quiet map inherited progress");
    map.MarkMergeTransition({bottom}, {bottom}); map.NotifyBucketCreated(5);
    uint64_t hold = 0;
    Require(map.PrepareLevelForActiveIncoming(bottom, 2 * count, target, &hold, 5) == Result::kReady && hold != 0,
            "owner fixture did not publish migration");
    Require(map.StagingMigrationOwner(bottom) == hold && map.StagingMigrationOwner(tier) == 0,
            "migration ownership leaked across levels");
    Require(!Peer::NeedsProgress(db, bottom), "optional owner promoted before required wait");

    std::atomic<bool> finish{false}, owner_acquired{false}, other_acquired{false};
    auto feedback = [&](uint32_t level) -> Gate::Control {
        if (finish.load() || Peer::NeedsProgress(db, level)) return 1.0;
        return {0, 0.0}; // No credits and no concurrency from foreground.
    };
    Gate owner([&] { return feedback(bottom); }), other([&] { return feedback(tier); });
    Gate::Capacity owner_capacity(&owner, 8192), other_capacity(&other, 8192);
    std::thread owner_thread([&] {
        auto permit = owner.Acquire(4096); owner_acquired.store(true);
        while (!finish.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    std::thread other_thread([&] { auto permit = other.Acquire(4096); other_acquired.store(true); });
    struct Join {
        std::atomic<bool>& finish; std::thread& a; std::thread& b;
        ~Join() { finish.store(true); if (a.joinable()) a.join(); if (b.joinable()) b.join(); }
    } join{finish, owner_thread, other_thread};
    Require(Until([&] { return owner.GetStats().waits && other.GetStats().waits; }) &&
                !owner_acquired.load() && !other_acquired.load(), "zero-rate producer was not held");
    map.MarkMergeTransition({tier}, {tier}); map.NotifyBucketCreated(3);
    uint64_t refused = 0;
    Require(map.PrepareLevelForActiveIncoming(tier, 64 * count, target, &refused, 3) == Result::kDeferred && refused == 0,
            "required growth did not wait on foreign owner");
    Peer::RequiredWait(db);
    Require(Until([&] { return owner_acquired.load(); }), "required staging owner never gained I/O admission");
    Require(Peer::NeedsProgress(db, bottom) && !Peer::NeedsProgress(db, tier) && !other_acquired.load(),
            "required wait promoted unrelated optional work");
    {
        auto overlapping = owner.Acquire(4096);
        Require(owner.GetStats().inflight == 8192 && !owner.GetStats().byte_rate,
                "owner retained byte or concurrency restriction");
    }
    finish.store(true); owner_thread.join(); other_thread.join();
    Require(owner.GetStats().inflight == 0 && other.GetStats().inflight == 0, "I/O credits did not drain");
    map.UnmarkMergeTransition({tier}, {tier});
    Require(map.ReleaseActiveIncomingMigration(bottom, hold), "owner release");
    map.UnmarkMergeTransition({bottom}, {bottom});
    Require(map.SettleReleasedMigrationForSource(bottom) && !Peer::NeedsProgress(db, bottom),
            "settled migration retained required progress");

    // A new incarnation on the SAME level does not inherit the old request.
    map.MarkMergeTransition({bottom}, {bottom});
    uint64_t next = 0;
    Require(map.PrepareLevelForActiveIncoming(bottom, 8 * count, target, &next, 5) == Result::kReady && next > hold,
            "replacement owner fixture");
    Require(!Peer::NeedsProgress(db, bottom), "stale request promoted a later migration");
    Peer::RequiredWait(db);
    Require(Peer::NeedsProgress(db, bottom) && !Peer::NeedsProgress(db, tier), "new required dependency not recognized");
    Require(map.ReleaseActiveIncomingMigration(bottom, next), "replacement owner release");
    map.UnmarkMergeTransition({bottom}, {bottom});
    Require(map.SettleReleasedMigrationForSource(bottom), "replacement owner settle");
    const auto memory = map.GetMemoryBreakdown();
    Require(!memory.migrating && memory.staging_entries == 0 && memory.duplicate_entries == 0,
            "staging memory or duplicate routes retained");
    for (const auto& [hashes, value] : {std::pair{&tier_hashes, uint16_t{2}}, std::pair{&bottom_hashes, uint16_t{4}}})
        for (uint64_t hash : *hashes) {
            const auto found = map.GetByHash(hash);
            Require(std::find(found.begin(), found.end(), value) != found.end(), "migration lost a route");
        }
}
}
int main() {
    try { Check(); std::cout << "staging_migration_progress: exact owner, I/O overlap, isolation, expiry and routes OK\n"; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
