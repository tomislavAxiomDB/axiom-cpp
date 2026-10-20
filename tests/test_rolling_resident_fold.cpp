#include "compaction_retirement_gate.h"
#include "bucket_id_allocator.h"
#include "bucket_metadata.h"
#include "database.h"
#include "flush.h"
#include "rolling_fold_policy.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct RollingResidentFoldTestPeer {
    static inline std::shared_ptr<const BucketMetadata> pinned_image;
    static void PinAndInspect(Database& db, uint16_t id) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        if (!db.bucket_metadata_.count(id)) throw std::runtime_error("pin missing resident");
        if (pinned_image) throw std::runtime_error("overlapping test pins");
        pinned_image = db.bucket_metadata_.at(id);
        test::CompactionRetirementGate::Arm(db.config_.data_directory, pinned_image->bucket_id);
    }
    static void Release(Database&, uint16_t) {
        test::CompactionRetirementGate::Release();
        pinned_image.reset();
    }
    static bool Published(Database& db, uint16_t old) {
        const auto runs = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        return std::any_of(runs.begin(), runs.end(), [old](const auto& r) { return r.id != old; });
    }
    static void ArmScanPressure(Database& db) {
        std::lock_guard<std::mutex> lock(db.scan_fold_mutex_);
        db.scan_fold_policy_ = ScanFoldPolicy{db.GetConfig().optional_compaction_mode};
        ScanFoldPolicy::Sample sample;
        sample.now_ns = 1;
        db.scan_fold_policy_.Observe(sample);
        for (int i = 0; i < 2; ++i) {
            sample.now_ns += 1000000000ull;
            sample.scans += 100000; sample.runs += 200000;
            sample.pages += 200000; sample.scan_io_pages += 200000;
            db.scan_fold_policy_.Observe(sample);
        }
        if (!db.scan_fold_policy_.Eligible()) throw std::runtime_error("test scan pressure ineligible");
        db.scan_fold_sample_ns_ = UINT64_MAX;
    }
};
} // namespace axiom

namespace {
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Model = std::map<uint64_t, uint8_t>;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < 8; ++i) { key[7-i] = static_cast<uint8_t>(n); n >>= 8; }
    return key;
}
std::vector<uint8_t> Value(uint64_t n, uint8_t v) {
    std::vector<uint8_t> out(n % 4096 == 0 ? 9000 : 72 + n % 31, v);
    const auto key = Key(n);
    std::copy(key.begin(), key.end(), out.begin());
    return out;
}
axiom::DatabaseConfig Config(const fs::path& dir, bool enabled = true) {
    axiom::DatabaseConfig c;
    c.data_directory = dir.string(); c.size_tiered = true;
    c.rolling_bottom = true; c.rolling_oversized_fold = enabled;
    c.k_l0 = 2; c.k_general = 8; c.l0_max_generations = 2;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10; c.memtable_expected_entry_bytes = 96;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 2; c.merge_partitions = 4;
    c.disable_wal = true; c.trlmap_bit_space_power = 20; c.trlmap_lookahead_bits = 12;
    c.trlmap_widen_fill_ratio = 0;
    c.malloc_trim_interval_ms = 0; c.fold_idle_ms = 0;
    return c;
}
axiom::DatabaseConfig OptionalConfig(const fs::path& dir) {
    auto c = Config(dir);
    c.fold_idle_ms = 1; c.fold_min_runs = 2; c.fold_l0_min_runs = 0;
    return c;
}
std::vector<axiom::TRLMap::LevelConfig> Levels() {
    std::vector<axiom::TRLMap::LevelConfig> result;
    for (auto [lo, hi] : {std::pair<uint16_t,uint16_t>{0,1}, {2,3}, {4,7}, {12,13}}) {
        axiom::TRLMap::LevelConfig c;
        c.bitSpacePower = 20; c.lookaheadBits = 12;
        c.valueMin = lo; c.valueMax = hi; c.valueBits = lo == 4 ? 2 : 1;
        result.push_back(c);
    }
    return result;
}
uint16_t Prepare(const fs::path& dir, Model& model, bool carry, bool oversized) {
    fs::create_directory(dir);
    { axiom::Database empty(Config(dir)); empty.Shutdown(); }
    axiom::TRLMap map(Levels(), 1, dir.string(), false, .05);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator alloc(dir.string(), 19, {{0,3},{4,11},{12,19}});
    std::error_code ec;
    Require(alloc.Load(ec) && !ec, "fixture allocator");
    uint64_t seq = 1;
    auto write = [&](uint32_t tier, uint32_t window, const std::vector<uint64_t>& keys, uint8_t v) {
        const std::string id = alloc.AllocateBucketInTier(tier, ec, window);
        Require(!id.empty() && !ec, "fixture allocation");
        const auto number = static_cast<uint16_t>(alloc.ParseBucketId(id));
        map.NotifyBucketCreated(number);
        axiom::Memtable mem(64u << 20, 96);
        const uint64_t first = seq;
        for (uint64_t n : keys) {
            auto key = Key(n); auto value = Value(n, v);
            Require(mem.Put(key.data(), key.size(), value.data(), value.size(), seq++) ==
                    axiom::Memtable::PutResult::kInserted, "fixture Put");
            model[n] = v;
        }
        Require(axiom::FlushMemtables({&mem}, id, dir.string(), 16, 16, 3, &map, ec,
                    nullptr, true).has_value() && !ec, "fixture flush");
        Require(alloc.RegisterCompactedRun(number, first, seq-1, ec) && !ec, "fixture marker");
        return number;
    };
    std::vector<uint64_t> resident;
    for (uint64_t n = 0; n < (oversized ? 2048u : 32768u); ++n) resident.push_back(n);
    const uint16_t old = write(2, 2, resident, 1);
    for (size_t j = 0; j < (carry ? 3u : 4u); ++j) {
        std::vector<uint64_t> keys;
        for (uint64_t n = 0; n < 256; ++n) keys.push_back(n);
        for (uint64_t n = 0; n < 4096; ++n) keys.push_back(40000 + j*4096 + n);
        write(1, 4, keys, static_cast<uint8_t>(j+2));
    }
    return old;
}
void Trigger(axiom::Database& db, Model& model, uint64_t base = 100000) {
    for (size_t f = 0; f < 2; ++f) {
        for (uint64_t n = base + 128*f; n < base + 128*(f+1); ++n) {
            auto key = Key(n); auto value = Value(n, 9);
            Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "trigger Put");
            model[n] = 9;
        }
        db.ForceFlush();
    }
}
void Check(axiom::Database& db, const Model& model, bool all) {
    for (auto [n, v] : model) {
        if (!all && n % 127 != 0) continue;
        auto key = Key(n); std::vector<uint8_t> value; std::error_code ec;
        Require(db.Get(key.data(), key.size(), value, ec) && !ec && value == Value(n,v), "Get/recency");
    }
    const auto start = Key(0);
    std::vector<axiom::Database::ScanRecord> rows; std::error_code ec;
    const size_t count = all ? model.size()+1 : 300;
    Require(db.Scan(start.data(), start.size(), count, rows, ec) && !ec, "Scan");
    Require(rows.size() == std::min(count, model.size()), "scan cardinality");
    auto expected = model.begin();
    for (const auto& row : rows) {
        auto key = Key(expected->first);
        if (row.key != std::vector<uint8_t>(key.begin(), key.end()) ||
            row.value != Value(expected->first, expected->second)) {
            std::cerr << "scan mismatch expected-key=" << expected->first
                      << " expected-version=" << unsigned(expected->second)
                      << " actual-version=" << (row.value.empty() ? -1 : int(row.value.back()))
                      << " rows=" << rows.size() << '\n'
                      << db.DebugFailureSnapshot(key.data(), key.size()) << '\n';
            throw std::runtime_error("scan order/recency");
        }
        ++expected;
    }
}
template<class Predicate> bool Until(Predicate pred) {
    const auto end = std::chrono::steady_clock::now()+20s;
    while (!pred() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
    return pred();
}
void Run(const fs::path& dir, bool carry, bool oversized, bool enabled = true) {
    std::cerr << "[oversized-test] " << dir << '\n';
    ::setenv("AXIOM_EXACT_COHORT_CARRY", carry ? "1" : "0", 1);
    Model model; const uint16_t old = Prepare(dir, model, carry, oversized);
    {
        axiom::Database db(Config(dir, enabled));
        auto* map = db.GetTRLMap();
        // Establish genuine resident width debt while the upstream is empty;
        // no source merge is runnable until Trigger creates an L0 generation.
        if (oversized && enabled) {
            std::vector<uint64_t> hashes;
            for (uint64_t n = 0; n < 2048; ++n) { auto k = Key(n); hashes.push_back(map->HashOfKey(k.data(), k.size())); }
            map->DrainInsertDelta();
            const auto cfg = map->GetLevelLayout()[3].cfg;
            Require(cfg.lookaheadBits >= 4, "no room for test debt");
            map->RemoveRoutesByHashBatch(hashes.data(), hashes.size(), {old});
            map->NotifyBucketCreatedCapped(old, cfg.bitSpacePower+cfg.lookaheadBits-3, false);
            map->PutHashBatch(hashes.data(), hashes.size(), old, std::string());
        }
        axiom::RollingResidentFoldTestPeer::PinAndInspect(db, old);
        bool pinned = true;
        try {
            Trigger(db, model);
            Require(Until([&] { return axiom::RollingResidentFoldTestPeer::Published(db, old); }),
                    "replacement publication blocked by old reader");
            Check(db, model, false);
            // Publication and real reads progress while reclamation is pinned.
            Require(db.GetBucketIdAllocator()->GetPhysicalRunCountInTier(2) == 2,
                    "missing old/output generations at publication");
            axiom::RollingResidentFoldTestPeer::Release(db, old); pinned = false;
            Require(Until([&] { return db.CompactionQuiescent(); }), "merge failed to settle");
            const auto residents = db.GetBucketIdAllocator()->GetCompleteRunsInTier(2);
            const bool folded = oversized && enabled;
            Require(residents.size() == (folded ? 1u : 2u), "wrong fold/ordinary-sibling decision");
            Require(db.GetBucketIdAllocator()->NumTiers() == 3 &&
                    map->GetLevelLayout().back().cfg.valueBits == 1,
                    "fold rotated levels or added value bits");
            if (folded) {
                Require(residents.front().id != old, "resident not replaced");
                const auto cfg = map->GetLevelLayout().back().cfg;
                Require(map->GetValueWidth(static_cast<uint16_t>(residents.front().id)) == cfg.lookaheadBits,
                        "fresh fold retained old fingerprint debt");
            }
            if (carry) Require(db.GetExactCohortCarryCount() > 0, "exact carry not exercised");
            const auto mem = db.GetRouteTransientMemoryStats();
            Require(mem.gate_reserved_live_bytes == 0 && mem.gate_reserved_peak_bytes <= (8u<<20),
                    "route memory bound/leak");
            Check(db, model, true);
            if (folded) {
                const uint32_t retained = residents.front().id;
                for (uint64_t round = 0; round < 12 &&
                        db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size() == 1; ++round) {
                    Trigger(db, model, 200000 + round*256);
                    Require(Until([&] { return db.CompactionQuiescent(); }), "continued write stall");
                }
                const auto pair = db.GetBucketIdAllocator()->GetCompleteRunsInTier(2);
                Require(pair.size() == 2 && std::any_of(pair.begin(), pair.end(),
                        [retained](const auto& r) { return r.id == retained; }),
                        "small next arrival rewrote the enlarged resident instead of becoming a sibling");
                Check(db, model, true);
            }
        } catch (...) {
            if (pinned) axiom::RollingResidentFoldTestPeer::Release(db, old);
            throw;
        }
        db.Shutdown();
    }
    axiom::Database reopened(Config(dir, enabled));
    Check(reopened, model, true); reopened.Shutdown();
}
void Crash(const fs::path& dir, bool carry, bool registered, bool before_registration = false) {
    std::cerr << "[oversized-test] " << dir << '\n';
    ::setenv("AXIOM_EXACT_COHORT_CARRY", carry ? "1" : "0", 1);
    Model model; Prepare(dir, model, carry, true);
    for (uint64_t n = 100000; n < 100256; ++n) model[n] = 9;
    const pid_t child = ::fork(); Require(child >= 0, "fork");
    if (child == 0) {
        ::setenv(before_registration ? "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION" :
                  registered ? "AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION" :
                  "AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH", "1", 1);
        axiom::Database db(Config(dir)); Trigger(db, model);
        Until([&] { return db.CompactionQuiescent(); });
        ::_exit(99);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == (before_registration ? 87 : 88),
            "fold crash boundary not reached");
    axiom::Database recovered(Config(dir));
    Check(recovered, model, true); recovered.Shutdown();
}
void Optional(const fs::path& dir) {
    std::cerr << "[oversized-test] " << dir << '\n';
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "0", 1);
    Model model;
    const uint16_t old = Prepare(dir, model, false, true);
    {
        axiom::Database db(OptionalConfig(dir));
        Require(db.IdleFolds() == 0, "point-only fixture admitted optional work");
        axiom::RollingResidentFoldTestPeer::PinAndInspect(db, old);
        bool pinned = true;
        try {
            // L0 is empty: no required capacity merge can disguise a missed
            // optional fusion. Hold the old resident through publication.
            axiom::RollingResidentFoldTestPeer::ArmScanPressure(db);
            Require(Until([&] { return axiom::RollingResidentFoldTestPeer::Published(db, old); }),
                    "optional publication blocked by resident reader");
            Check(db, model, false);
            Require(db.GetBucketIdAllocator()->GetPhysicalRunCountInTier(2) == 2,
                    "optional publication lost old or output generation");
            axiom::RollingResidentFoldTestPeer::Release(db, old); pinned = false;
            Require(Until([&] { return db.CompactionQuiescent(); }), "optional fusion did not settle");
            const auto bottom = db.GetBucketIdAllocator()->GetCompleteRunsInTier(2);
            Require(db.IdleFolds() == 1 && bottom.size() == 1 && bottom.front().id != old,
                    "optional oversized promotion manufactured an intermediate bottom sibling");
            Require(db.GetBucketIdAllocator()->NumTiers() == 3 &&
                    db.GetTRLMap()->GetLevelLayout().back().cfg.valueBits == 1,
                    "optional fusion changed bottom geometry");
            const auto mem = db.GetRouteTransientMemoryStats();
            Require(mem.gate_reserved_live_bytes == 0 && mem.gate_reserved_peak_bytes <= (8u<<20),
                    "optional fusion route memory bound/leak");
            Check(db, model, true);
        } catch (...) {
            if (pinned) axiom::RollingResidentFoldTestPeer::Release(db, old);
            throw;
        }
        db.Shutdown();
    }
    axiom::Database reopened(Config(dir));
    Check(reopened, model, true); reopened.Shutdown();
}
void OptionalCrash(const fs::path& dir, const char* hook, int expected) {
    std::cerr << "[oversized-test] " << dir << '\n';
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "0", 1);
    Model model;
    const uint16_t old = Prepare(dir, model, false, true);
    const pid_t child = ::fork(); Require(child >= 0, "optional fork");
    if (child == 0) {
        ::setenv(hook, "1", 1);
        axiom::Database db(OptionalConfig(dir));
        axiom::RollingResidentFoldTestPeer::ArmScanPressure(db);
        // IdleFolds counts selection before the coordinator publishes its
        // in-flight reservation. Quiescence in that interval is not completion:
        // exiting there can kill the job before it reaches the crash hook.
        // Publication proves this particular operation entered its lifetime.
        // Earlier crash hooks terminate the child while it waits here.
        Require(Until([&] { return axiom::RollingResidentFoldTestPeer::Published(db, old); }),
                "optional crash fixture never published");
        Require(Until([&] { return db.CompactionQuiescent(); }),
                "optional crash fixture never settled");
        ::_exit(99);
    }
    int status = 0;
    const bool waited = ::waitpid(child, &status, 0) == child;
    const bool reached = waited && WIFEXITED(status) && WEXITSTATUS(status) == expected;
    if (!reached)
        std::cerr << "optional crash hook=" << hook << " expected-exit=" << expected
                  << " wait-status=" << status << " waited=" << waited << '\n';
    Require(reached, "optional crash boundary not reached");
    axiom::Database recovered(Config(dir));
    Check(recovered, model, true); recovered.Shutdown();
}
} // namespace
int main(int argc, char** argv) {
    try {
        ::unsetenv("AXIOM_ROLLING_OVERSIZED_FOLD");
        ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
        ::setenv("AXIOM_FUSE_UPPER_COHORTS", "0", 1);
        static_assert(!axiom::ShouldFoldOversizedIncoming(0,0));
        static_assert(!axiom::ShouldFoldOversizedIncoming(399,100));
        static_assert(axiom::ShouldFoldOversizedIncoming(400,100));
        static_assert(!axiom::ShouldFoldOversizedIncoming(UINT64_MAX,UINT64_MAX));
        static_assert(axiom::ShouldFoldOversizedIncoming(UINT64_MAX,UINT64_MAX/4));
        std::string pattern = (fs::temp_directory_path()/"axiom-oversized-XXXXXX").string();
        Require(::mkdtemp(pattern.data()) != nullptr, "mkdtemp");
        const fs::path root(pattern);
        Require(argc == 1 || (argc == 2 && std::string(argv[1]) == "--optional-only"),
                "unknown test argument");
        Optional(root/"optional");
        if (argc == 2) {
            fs::remove_all(root);
            std::cout << "optional oversized rolling fusion PASS\n";
            return 0;
        }
        OptionalCrash(root/"optional-terminal", "AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH", 88);
        OptionalCrash(root/"optional-registered",
                      "AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION", 88);
        OptionalCrash(root/"optional-pre-marker", "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION", 87);
        Run(root/"ordinary", false, true);
        Run(root/"carry", true, true);
        Run(root/"comparable", false, false);
        Run(root/"disabled", false, true, false);
        Crash(root/"ordinary-terminal", false, false);
        Crash(root/"ordinary-registered", false, true);
        Crash(root/"carry-terminal", true, false);
        Crash(root/"carry-registered", true, true);
        Crash(root/"ordinary-pre-marker", false, false, true);
        Crash(root/"carry-pre-marker", true, false, true);
        fs::remove_all(root); // This invocation's mkdtemp fixture only.
        std::cout << "oversized rolling fold: threshold, carry, reads, memory, K, reopen/crashes PASS\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "oversized rolling fold: " << e.what() << '\n'; return 1; }
}
