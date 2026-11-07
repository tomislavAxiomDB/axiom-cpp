#include "compaction_retirement_gate.h"
// Exercise real 8/4/2 rolling geometry: tiny full penultimate cohorts must
// absorb arrivals without reprocessing the bottom. No mock route transfer.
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
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct RollingSizingTestPeer {
    static inline std::shared_ptr<const BucketMetadata> pinned_image;
    static void IndependentSizedResident(Database& db) {
        if (db.CanGrowYoungPreterminal(1))
            throw std::runtime_error("normally sized resident was selected for mandatory growth");
    }
    static void BottomSiblingPlan(Database& db, bool scan_driven) {
        if (!db.CanGrowYoungResident(2, false) || !db.CanGrowYoungResident(2, true))
            throw std::runtime_error("small bottom sibling has no growth path");
        if (db.TierWantsMerge(3, 4))
            throw std::runtime_error("count-based bottom demand bypassed small sibling growth");
        if (scan_driven) {
            const auto plans = db.SnapshotScanFoldTopology(4);
            if (std::none_of(plans.begin(), plans.end(), [](const auto& p) {
                    return p.source_tier == 2 && p.grow_resident;
                })) throw std::runtime_error("scan plan excluded small bottom sibling");
        }
    }
    static void FullDestinationOverridesFreeSlotSizing(Database& db) {
        const auto source = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        const auto residents = db.bucket_id_allocator_->GetCompleteRunsInTier(3);
        if (residents.size() != 2 || source.empty())
            throw std::runtime_error("small sibling case is not a full destination");
        uint64_t incoming = 0, young = 0;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            for (const auto& run : source)
                incoming += db.bucket_metadata_.at(run.id)->data_pages();
            young = db.bucket_metadata_.at(residents.back().id)->data_pages();
        }
        if (ShouldGrowResidentByIncomingSize(incoming, source.size(),
                db.RunsPerMergeForTier(2), young))
            throw std::runtime_error("small sibling case accidentally meets free-slot sizing");
        if (!db.CanGrowYoungResident(2, false) || db.TierWantsMerge(3, 4))
            throw std::runtime_error("free-slot sizing vetoed the cheaper full-destination replacement");
    }
    static void HoldReference(Database& db, bool held) {
        std::lock_guard<std::mutex> lock(db.compacting_mutex_);
        if (held) {
            if (!db.merging_tiers_.insert(3).second)
                throw std::runtime_error("reference tier already claimed");
        } else {
            db.merging_tiers_.erase(3);
        }
    }
    static void SubfractionFeeder(Database& db, size_t expected_runs, bool expected_plan = true) {
        const auto source = db.bucket_id_allocator_->GetCompleteRunsInTier(1);
        const auto residents = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        if (source.size() != expected_runs || residents.empty() || db.UpstreamNeedsRoom(1))
            throw std::runtime_error("scan feeder fixture has wrong shape/upstream capacity demand");
        uint64_t incoming = 0, young = 0;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            for (const auto& run : source) incoming += db.bucket_metadata_.at(run.id)->data_pages();
            young = db.bucket_metadata_.at(residents.back().id)->data_pages();
        }
        if (RollingGrowthAmortized(incoming, young, 4))
            throw std::runtime_error("scan feeder fixture accidentally meets growth fraction");
        const auto plans = db.SnapshotScanFoldTopology(4);
        const bool planned = std::any_of(plans.begin(), plans.end(), [](const auto& p) {
                return p.source_tier == 1 && p.grow_resident;
            });
        if (planned != expected_plan) throw std::runtime_error("wrong subfraction scan choice");
    }
    static void UpperPlan(Database& db) {
        if (db.CanGrowYoungPreterminal(1) || !db.CanGrowYoungResident(1, true))
            throw std::runtime_error("upper growth missing or changed required load scheduling");
        const auto plans = db.SnapshotScanFoldTopology(5);
        if (std::none_of(plans.begin(), plans.end(), [](const auto& p) {
                return p.source_tier == 1 && p.grow_resident;
            })) throw std::runtime_error("small upper resident has no local growth candidate");
    }
    static void EmptyFeederPlan(Database& db) {
        if (!db.bucket_id_allocator_->GetCompleteRunsInTier(1).empty() ||
            !db.CanGrowYoungResident(1, true))
            throw std::runtime_error("empty feeder fixture lacks hypothetical upstream growth");
        const auto plans = db.SnapshotScanFoldTopology(5);
        if (std::none_of(plans.begin(), plans.end(), [](const auto& p) {
                return p.source_tier == 2 && !p.grow_resident;
            })) throw std::runtime_error("hypothetical upstream growth blocked runnable coalescing");
    }
    static void Inspect(Database& db, bool scan_driven) {
        // Required preterminal work is due by count (no mass hold); young
        // growth of the preterminal is still preferred by the scheduler.
        if (!db.CanGrowYoungResident(1, scan_driven))
            throw std::runtime_error("resident growth missing for the tested demand");
        if (db.TierWantsMerge(3))
            throw std::runtime_error("bottom merge due without a full bottom");
        for (const auto& plan : db.SnapshotScanFoldTopology(4))
            // In-place siblings do not promote into the protected bottom.
            // Continue rejecting every undersized downward promotion.
            if (!plan.same_tier &&
                (plan.source_tier == 2 || (plan.source_tier == 1 && !plan.grow_resident)))
                throw std::runtime_error("optional promotion bypasses mass rule");
    }
    // A feeder run withdrawn for retirement (MarkRunsRetiring) stays physical
    // until RemoveRun. The bottom hold must not read that transient as
    // "cannot grow": measured in every 5B run, the 562 GB bottom rewrite began
    // inside exactly this window of an unrelated feeder-resident fold.
    // The settled check still decides on settled tiers only.
    static void RetireWindowHolds(Database& db, bool full, bool scan_driven) {
        const auto feeder = db.bucket_id_allocator_->GetCompleteRunsInTier(1);
        if (feeder.empty()) throw std::runtime_error("held fixture has no feeder run");
        const uint32_t id = feeder.front().id;
        std::error_code ec;
        if (!db.bucket_id_allocator_->MarkRunsRetiring({id}, ec))
            throw std::runtime_error("could not open a retirement window");
        const bool wants_bottom = db.TierWantsMerge(3);
        const bool wants_preterminal = full && db.TierWantsMerge(2);
        db.bucket_id_allocator_->NotifyCompactedRunComplete(id);
        if (wants_bottom || wants_preterminal)
            throw std::runtime_error("retiring feeder run lifted the bottom hold");
        if (!db.CanGrowYoungResident(1, scan_driven) || db.TierWantsMerge(3))
            throw std::runtime_error("retirement window did not restore the held state");
    }
    static void PinAndInspect(Database& db, uint16_t id) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        if (!db.bucket_metadata_.count(id)) throw std::runtime_error("missing pin");
        if (pinned_image) throw std::runtime_error("overlapping test pins");
        pinned_image = db.bucket_metadata_.at(id);
        test::CompactionRetirementGate::Arm(db.config_.data_directory, pinned_image->bucket_id);
    }
    static void Release(Database&, uint16_t) {
        test::CompactionRetirementGate::Release();
        pinned_image.reset();
    }
    static bool Published(Database& db, uint16_t old) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& [value, transition] : db.young_transitions_)
            if (transition.old_bucket == old) return transition.output_complete;
        // Old allocator entries are marked retiring before lease drain, so
        // total complete-run count need not grow. Redirects are also cleared
        // at that boundary. The old metadata's withdrawal proves the complete
        // output is authoritative while this pinned old file is still alive.
        return db.bucket_route_redirects_.count(old) != 0 || !db.bucket_metadata_.count(old);
    }
    static void NoTransitions(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        if (!db.young_transitions_.empty())
            throw std::runtime_error("quiescent claims left a selected-value transition");
    }
    static bool SelectedPublication(Database& db, uint16_t old) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& [value, transition] : db.young_transitions_)
            if (transition.old_bucket == old && transition.output_complete) return true;
        return false;
    }
};
}

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Model = std::map<uint64_t, uint8_t>;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> out{};
    for (size_t i = 0; i < 8; ++i) { out[7-i] = n; n >>= 8; }
    return out;
}
std::vector<uint8_t> Value(uint64_t n, uint8_t v) {
    std::vector<uint8_t> out(n % 8192 == 0 ? 9000 : 72 + n % 31, v);
    auto key = Key(n); std::copy(key.begin(), key.end(), out.begin()); return out;
}
axiom::DatabaseConfig Config(const fs::path& dir, bool optional = false) {
    axiom::DatabaseConfig c;
    c.data_directory = dir.string(); c.size_tiered = true; c.rolling_bottom = true;
    c.rolling_oversized_fold = true; c.k_l0 = 2; c.k_general = 8; c.l0_max_generations = 2;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10; c.memtable_expected_entry_bytes = 96;
    c.memtable_pipeline_budget_bytes = 8u << 20; c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1; c.num_compaction_threads = 2;
    c.merge_partitions = 4; c.disable_wal = true; c.trlmap_bit_space_power = 20;
    c.trlmap_lookahead_bits = 12; c.trlmap_widen_fill_ratio = 0;
    c.malloc_trim_interval_ms = 0; c.fold_idle_ms = optional ? 20 : 0;
    c.fold_min_runs = 2; c.fold_l0_min_runs = 0; return c;
}
std::vector<axiom::TRLMap::LevelConfig> Levels(bool upper = false, bool stable_upper = false) {
    std::vector<axiom::TRLMap::LevelConfig> out;
    std::vector<std::pair<uint16_t,uint16_t>> ranges{{0,1}, {2,3}, {4,11},
        {12, static_cast<uint16_t>(upper && !stable_upper ? 19 : 15)},
        {20, static_cast<uint16_t>(upper ? 23 : 21)}};
    if (upper) ranges.emplace_back(28,29);
    for (auto [lo, hi] : ranges) {
        axiom::TRLMap::LevelConfig c; c.valueMin = lo; c.valueMax = hi;
        c.valueBits = hi - lo == 7 ? 3 : hi - lo == 3 ? 2 : 1;
        // The full upper-resident fixture includes larger untouched siblings.
        // Start its routing partition at the required width so preparation
        // does not temporarily decline this job and select another legal
        // coalescing target. This isolates selected-value publication itself.
        c.bitSpacePower = upper && stable_upper && out.size() == 3 ? 22 : 20;
        c.lookaheadBits = 32 - c.bitSpacePower; out.push_back(c);
    }
    return out;
}
using Stamp = std::pair<fs::path, struct stat>;
std::vector<Stamp> Bottom(const fs::path& dir, uint32_t base = 20, uint32_t span = 2) {
    std::vector<Stamp> out;
    for (const auto& p : fs::directory_iterator(dir)) {
        const auto name = p.path().filename().string();
        bool selected = false;
        for (uint32_t id = base; id < base+span; ++id)
            selected = selected || name.rfind("bucket-" + std::to_string(id) + "-",0) == 0;
        if (!selected || p.path().extension() != ".sst") continue;
        struct stat st{}; Require(::stat(p.path().c_str(), &st) == 0, "stat"); out.emplace_back(p.path(), st);
    }
    Require(!out.empty(), "no bottom files"); return out;
}
void Unchanged(const std::vector<Stamp>& stamps) {
    for (const auto& [path, before] : stamps) {
        struct stat now{};
        Require(::stat(path.c_str(), &now) == 0 && now.st_ino == before.st_ino &&
            now.st_size == before.st_size && now.st_mtim.tv_sec == before.st_mtim.tv_sec &&
            now.st_mtim.tv_nsec == before.st_mtim.tv_nsec, "bottom was rewritten");
    }
}
void Add(const fs::path& dir, Model& model, size_t residents, size_t feeders, unsigned round,
         size_t resident_records = 512, size_t feeder_records = 512,
         bool upper = false, bool stable_upper = false, size_t older_records = 0,
         bool full_bottom = false, size_t bottom_young_records = 65536) {
    if (round == 0) {
        fs::create_directory(dir);
        // Seed an empty, valid four-tier durable layout before any run exists.
        { std::ofstream out(dir/"layout.meta");
          out << "format=graded-bottom-v1 k_l0=2 k_general=8 l0gens=2 active_tiers="
              << (upper ? 5 : 4) << '\n'; }
        // Retained four-wide ancestors are a valid post-deepening layout.
        { axiom::TRLMap seed(Levels(upper,stable_upper),1,dir.string(),false,.05); }
        axiom::Database empty(Config(dir)); empty.Shutdown();
    }
    axiom::TRLMap map(Levels(upper,stable_upper), 1, dir.string(), false, .05); map.SetInsertDeltaCap(0);
    std::vector<std::pair<uint32_t,uint32_t>> ranges{{0,3},{4,11},{12,19},{20,27}};
    if (upper) ranges.emplace_back(28,35);
    axiom::BucketIdAllocator alloc(dir.string(), upper ? 35 : 27, ranges);
    std::error_code ec; Require(alloc.Load(ec) && !ec, "load fixture");
    uint64_t seq = 1000000ull * round + 1;
    auto write = [&](uint32_t tier, uint32_t window, uint64_t start, size_t count, uint8_t version) {
        const auto id = alloc.AllocateBucketInTier(tier, ec, window);
        Require(!id.empty() && !ec, "allocate fixture");
        const auto number = alloc.ParseBucketId(id); map.NotifyBucketCreated(number);
        axiom::Memtable mem(64u << 20, 96); const uint64_t first = seq;
        for (size_t i = 0; i < count; ++i) {
            const uint64_t n = i < 64 ? i : start + i;
            auto key = Key(n); auto val = Value(n, version);
            Require(mem.Put(key.data(), key.size(), val.data(), val.size(), seq++) ==
                axiom::Memtable::PutResult::kInserted, "fixture Put"); model[n] = version;
        }
        Require(axiom::FlushMemtables({&mem},id,dir.string(),16,16,3,&map,ec,nullptr,true).has_value() && !ec,
                "flush fixture");
        Require(alloc.RegisterCompactedRun(number,first,seq-1,ec) && !ec, "register fixture");
    };
    if (round == 0) {
        // A full two-run bottom under a full preterminal is a count-due
        // bottom merge (no mass hold on required work). Growth fixtures keep
        // one bottom run so they isolate preterminal growth; the count-due
        // case is CountFullBottomMerges.
        if (upper || full_bottom) {
            write(upper ? 4 : 3,2,0,65536,1);
            write(upper ? 4 : 3,2,65536,bottom_young_records,2);
        } else {
            write(3,2,0,131072,1);
        }
        if (upper) { write(3,4,300000,32768,2); write(3,4,340000,32768,2); }
        for (size_t i = 0; i < residents; ++i)
            write(2,upper && !stable_upper ? 8 : 4,131072+i*16384,
                  older_records && i + 1 < residents ? older_records : resident_records,3+i);
    }
    Require(alloc.GetCompleteRunsInTier(1).size() <= 1, "feeder did not drain");
    while (alloc.GetCompleteRunsInTier(1).size() < feeders) {
        auto i = alloc.GetCompleteRunsInTier(1).size();
        write(1,8,200000 + round*16384+i*1024,feeder_records,10+round);
    }
}
void Check(axiom::Database& db, const Model& model, bool all = false, bool scan_only = false) {
    for (auto [n,v] : model) {
        if (scan_only) break;
        // Every overwritten/new key is checked by Get; sample the untouched
        // bottom and verify ALL rows with the ordered scan below. Hundreds of
        // thousands of redundant O_DIRECT point reads otherwise dominate this
        // correctness gate on slow scratch filesystems.
        if (all && n >= 64 && n < 131072 && n % 127) continue;
        if (!all && n > 64 && n % 997) continue;
        auto k = Key(n); std::vector<uint8_t> val; std::error_code ec;
        Require(db.Get(k.data(),k.size(),val,ec) && !ec && val == Value(n,v), "Get recency");
    }
    auto start = Key(0); std::vector<axiom::Database::ScanRecord> rows; std::error_code ec;
    Require(db.Scan(start.data(),start.size(),all ? model.size()+1 : 300,rows,ec) && !ec, "Scan");
    Require(rows.size() == (all ? model.size() : 300), "scan cardinality");
    auto want = model.begin();
    for (const auto& row : rows) {
        auto k = Key(want->first);
        Require(row.key == std::vector<uint8_t>(k.begin(),k.end()) && row.value == Value(want->first,want->second),
            "scan recency/order"); ++want;
    }
}
void Trigger(axiom::Database& db, Model& model, unsigned round) {
    for (unsigned f = 0; f < 2; ++f) {
        for (uint64_t n = 400000 + round*1024 + f*128; n < 400000+round*1024+(f+1)*128; ++n) {
            auto k = Key(n); auto v = Value(n, 30+round);
            Require(!db.Put(k.data(),k.size(),v.data(),v.size()), "trigger Put"); model[n] = 30+round;
        }
        db.ForceFlush();
    }
}
template<class F> bool Until(F f) {
    const auto end = std::chrono::steady_clock::now()+20s;
    for (;;) {
        if (f()) return true;
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(1ms);
    }
}
// Two incoming full merges each have approximately the same payload as an
// existing destination run. They must use the two free slots, even though
// the deeper reference would prescribe much larger destination runs.
void IndependentSizedResident(const fs::path& dir, size_t resident_records = 4096) {
    std::cerr << "independent resident case: " << dir.filename() << '\n';
    Model model;
    for (unsigned round = 0; round != 2; ++round) {
        Add(dir, model, 2, 8, round, resident_records, 512);
        const auto residents = Bottom(dir, 12, 4);
        const auto bottom = Bottom(dir);
        axiom::Database db(Config(dir));
        axiom::RollingSizingTestPeer::IndependentSizedResident(db);
        Trigger(db, model, round);
        Require(Until([&] {
            Check(db, model);
            return db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size() == 3 + round &&
                db.CompactionQuiescent();
        }), "independent normal-sized output did not make progress");
        Unchanged(residents); Unchanged(bottom);
        Require(db.GetBucketIdAllocator()->NumTiers() == 4, "normal peers changed depth");
        Check(db, model, true); db.Shutdown();
        axiom::Database reopened(Config(dir));
        Check(reopened, model, true); reopened.Shutdown();
    }
}
void Run(const fs::path& dir, size_t residents, bool optional, size_t scan_batch = 0,
         bool upper = false, bool stable_upper = false, bool singleton = false) {
    std::cerr << "rolling sizing case: " << dir.filename() << '\n';
    Model model;
    // Once a small resident reaches normal incoming size, later writes must
    // create independent peers. IndependentSizedResident covers that next
    // stage; repeated forced growth is no longer the required write policy.
    for (unsigned round = 0; round < 1; ++round) {
        Add(dir,model,residents,singleton ? 1 : scan_batch ? scan_batch : (optional ? 2 : 8),round,
            scan_batch ? 8192 : 512, scan_batch ? 64 : 512, upper, stable_upper,
            upper && stable_upper ? 8192 : 0);
        auto stamps = Bottom(dir, upper ? 28 : 20);
        const auto bottom_stamps = stamps;
        if (upper) { const auto reference = Bottom(dir,20,4); stamps.insert(stamps.end(),reference.begin(),reference.end()); }
        axiom::Database db(Config(dir, optional));
        if (upper) axiom::RollingSizingTestPeer::UpperPlan(db);
        else {
            axiom::RollingSizingTestPeer::Inspect(db,optional);
            axiom::RollingSizingTestPeer::RetireWindowHolds(db,residents == 4,optional);
        }
        if (scan_batch) axiom::RollingSizingTestPeer::SubfractionFeeder(db, scan_batch);
        const auto old = db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).back().id;
        axiom::RollingSizingTestPeer::PinAndInspect(db,old); bool pinned = true;
        bool reference_held = false;
        try {
            if (upper) {
                // Exercise resident growth while the cheaper grouped promotion
                // into the reference tier is unavailable. Grouped promotion has
                // its own reader, route-conservation and recovery coverage.
                axiom::RollingSizingTestPeer::HoldReference(db, true);
                reference_held = true;
            }
            // Point-only traffic must not coalesce a partial source cohort.
            if (optional) {
                const auto end = std::chrono::steady_clock::now()+450ms;
                while (std::chrono::steady_clock::now() < end) {
                    auto k = Key(1); std::vector<uint8_t> v; std::error_code ec;
                    Require(db.Get(k.data(),k.size(),v,ec), "point-only read");
                }
                Require(db.IdleFolds() == 0, "point-only optional work");
            } else Trigger(db,model,round);
            Require(Until([&] { Check(db,model,false,optional); return axiom::RollingSizingTestPeer::Published(db,old); }),
                "fold publication blocked by reader or sizing policy");
            Check(db,model);
            // Inspect this exact growth while its test-only directory-sync gate still
            // holds the source/destination claim. After release a newly legal
            // downstream fold may immediately coalesce the resident tier.
            Require(Until([&] {
                return db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size() == residents;
            }), "selected resident replacement changed logical run count");
            if (stable_upper || residents == 4)
                Require(axiom::RollingSizingTestPeer::SelectedPublication(db,old),
                        "stable growth fixture took an ordinary promotion instead");
            Require(db.GetBucketIdAllocator()->NumTiers() == (upper ? 5u : 4u) &&
                db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size() == residents, "slots/depth changed");
            const auto layout = db.GetTRLMap()->GetLevelLayout();
            Require(layout[3].cfg.valueBits == (upper && !stable_upper ? 3 : 2) &&
                layout[3].cfg.valueMin == 12 &&
                layout[3].cfg.valueMax == (upper && !stable_upper ? 19 : 15), "routing window expanded");
            // The reference tier is a nonparticipant in THIS growth. Once
            // its lease drains, scan-only pressure may legally coalesce into
            // that reference too; the actual bottom must remain untouched.
            Unchanged(stamps);
            axiom::RollingSizingTestPeer::Release(db,old); pinned = false;
            if (reference_held) {
                axiom::RollingSizingTestPeer::HoldReference(db, false);
                reference_held = false;
            }
            Require(Until([&] { return db.CompactionQuiescent(); }), "sizing drain stalled");
            axiom::RollingSizingTestPeer::NoTransitions(db);
            Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes <= (8u<<20), "route budget grew");
            Unchanged(bottom_stamps); Check(db,model,true);
        } catch (...) {
            if (pinned) axiom::RollingSizingTestPeer::Release(db,old);
            if (reference_held) axiom::RollingSizingTestPeer::HoldReference(db, false);
            throw;
        }
        db.Shutdown();
        axiom::Database reopened(Config(dir)); Check(reopened,model,true); reopened.Shutdown();
    }
}
bool Rewritten(const std::vector<Stamp>& stamps) {
    for (const auto& [path, before] : stamps) {
        struct stat now{};
        if (::stat(path.c_str(), &now) != 0 || now.st_ino != before.st_ino ||
            now.st_mtim.tv_sec != before.st_mtim.tv_sec ||
            now.st_mtim.tv_nsec != before.st_mtim.tv_nsec) return true;
    }
    return false;
}
// A full feeder under a full (4-run) preterminal cohort is due by count even
// though the cohort is far below one bottom run of mass: the cohort promotes
// into the bottom tier instead of growing its youngest run. Rows survive.
void FullCohortPromotes(const fs::path& dir) {
    Model model; Add(dir,model,4,8,0);
    axiom::Database db(Config(dir));
    Require(Until([&] {
        Check(db,model);
        return db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size() < 4 &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(3).size() >= 2 &&
            db.CompactionQuiescent();
    }), "count-full preterminal was held for mass");
    Check(db,model,true); db.Shutdown();
    axiom::Database reopened(Config(dir)); Check(reopened,model,true); reopened.Shutdown();
}
// A full bottom with similarly sized siblings still progresses under demand,
// even when the incoming tier is much smaller. Its merge or depth growth must
// not be blocked by the small-sibling replacement rule.
void CountFullBottomMerges(const fs::path& dir) {
    Model model; Add(dir,model,4,0,0,512,512,false,false,0,true);
    const auto bottom = Bottom(dir);
    axiom::Database db(Config(dir));
    const auto started = std::chrono::steady_clock::now();
    Require(Until([&] {
        return Rewritten(bottom) || db.GetBucketIdAllocator()->NumTiers() > 4;
    }), "count-full bottom was held for mass");
    std::cerr << "count-full bottom admitted in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count()
              << "s; verifying the complete merge\n";
    // The admission deadline proves that mass cannot hold a count-due job.
    // Body completion is separate: ASan plus concurrent model reads can take
    // longer than that deadline. Retain model reads throughout and the suite's
    // outer timeout, then verify every row and reopen after the job drains.
    while (!db.CompactionQuiescent()) {
        Check(db,model);
        std::this_thread::sleep_for(1ms);
    }
    std::cerr << "count-full bottom completed in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count()
              << "s\n";
    Check(db,model,true); db.Shutdown();
    axiom::Database reopened(Config(dir)); Check(reopened,model,true); reopened.Shutdown();
}
// Same geometry as the observed 164 GB + 9.6 GB bottom: the younger run is
// much smaller. Required writes and scan-funded arrivals must replace that
// run without touching its older sibling, adding a level or widening routes.
std::pair<uint16_t,uint16_t> BottomSiblingIds(const fs::path& dir) {
    axiom::BucketIdAllocator alloc(dir.string(),27,{{0,3},{4,11},{12,19},{20,27}});
    std::error_code ec;
    Require(alloc.Load(ec) && !ec,"load bottom sibling identities");
    const auto runs = alloc.GetCompleteRunsInTier(3);
    Require(runs.size() == 2,"bottom sibling count");
    return {static_cast<uint16_t>(runs.front().id),static_cast<uint16_t>(runs.back().id)};
}
void SmallBottomEligibility(const fs::path& dir) {
    Model model; Add(dir,model,3,0,0,512,512,false,false,0,true,4096);
    axiom::Database db(Config(dir));
    axiom::RollingSizingTestPeer::BottomSiblingPlan(db,false);
    axiom::RollingSizingTestPeer::FullDestinationOverridesFreeSlotSizing(db);
    Check(db,model,true); db.Shutdown();
}
void SmallBottomSibling(const fs::path& dir, bool optional, bool full_source = false) {
    Model model;
    // Seed actual upstream demand. Seven upstream runs plus a new L0 close
    // instead trigger a valid growth job one level higher and never demand
    // this edge. Eight complete upstream runs exercise this edge directly.
    Add(dir,model,optional ? 1 : full_source ? 4 : 3,optional ? 0 : 8,0,
        optional ? 2048 : 512,512,false,false,0,true,4096);
    const auto [older, young] = BottomSiblingIds(dir);
    const auto large = Bottom(dir,older,1);
    // Required work may begin as soon as Database starts its workers. Arm
    // the existing publication/retirement gate before that, not after open.
    axiom::test::CompactionRetirementGate::Arm(dir.string(),"bucket-"+std::to_string(young));
    axiom::Database db(Config(dir,optional));
    bool held = true;
    try {
        if (optional) axiom::RollingSizingTestPeer::BottomSiblingPlan(db,true);
        else Require(!db.CompactionQuiescent(),"required bottom growth invisible to drain");
        Require(Until([&] {
            Check(db,model,false,optional);
            return axiom::RollingSizingTestPeer::Published(db,young);
        }), "small bottom sibling did not absorb incoming work");
        Require(axiom::RollingSizingTestPeer::SelectedPublication(db,young),
                "bottom growth did not preserve the selected logical route value");
        Require(db.GetBucketIdAllocator()->NumTiers() == 4,
                "small bottom sibling caused another level");
        // Publication deliberately precedes withdrawing the old allocator
        // entry. During that interval both physical generations are complete
        // and name the same logical value. Wait for withdrawal while the
        // directory-sync gate keeps this exact replacement open for inspection.
        Require(Until([&] {
            Check(db,model);
            const auto runs = db.GetBucketIdAllocator()->GetCompleteRunsInTier(3);
            Require(std::all_of(runs.begin(),runs.end(),[](const auto& run) {
                return run.route_value == 20 || run.route_value == 21;
            }), "bottom publication introduced another logical route value");
            return runs.size() == 2 && std::none_of(runs.begin(),runs.end(),[young](const auto& run) {
                return run.id == young;
            });
        }), "bottom growth changed logical run count or failed to withdraw its old generation");
        const auto window = db.GetTRLMap()->GetLevelLayout().back().cfg;
        Require(window.valueMin == 20 && window.valueMax == 21 && window.valueBits == 1,
                "bottom growth expanded its routing window");
        Unchanged(large); Check(db,model);
        axiom::test::CompactionRetirementGate::Release(); held = false;
        Require(Until([&] { return db.CompactionQuiescent(); }), "bottom growth stranded required work");
        axiom::RollingSizingTestPeer::NoTransitions(db);
        Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes <= (8u<<20),
                "bottom growth exceeded the routing workspace bound");
        Unchanged(large); Check(db,model,true);
    } catch (...) {
        if (held) axiom::test::CompactionRetirementGate::Release();
        throw;
    }
    db.Shutdown();
    axiom::Database reopened(Config(dir)); Check(reopened,model,true); Unchanged(large); reopened.Shutdown();
}
void CrashSmallBottomSibling(const fs::path& dir, const char* hook, int expected) {
    Model model; Add(dir,model,3,8,0,512,512,false,false,0,true,4096);
    const auto large = Bottom(dir,BottomSiblingIds(dir).first,1);
    const pid_t child = fork(); Require(child >= 0, "fork bottom growth");
    if (child == 0) {
        setenv(hook,"1",1);
        axiom::Database db(Config(dir));
        Until([&] { return db.CompactionQuiescent(); });
        _exit(99);
    }
    int status = 0;
    Require(waitpid(child,&status,0) == child && WIFEXITED(status) && WEXITSTATUS(status) == expected,
            "bottom growth crash boundary not reached");
    axiom::Database recovered(Config(dir));
    Check(recovered,model,true); Unchanged(large); recovered.Shutdown();
}
void EmptyFeederCoalesces(const fs::path& dir) {
    Model model; Add(dir,model,2,0,0,512,512,true,false);
    const auto bottom = Bottom(dir,28);
    axiom::Database db(Config(dir,true));
    axiom::RollingSizingTestPeer::EmptyFeederPlan(db);
    Require(Until([&] {
        Check(db,model,false,true);
        return db.IdleFolds() > 0 &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).empty() && db.CompactionQuiescent();
    }), "runnable coalescing waited for a nonexistent upstream arrival");
    Unchanged(bottom); Check(db,model,true); db.Shutdown();
    axiom::Database reopened(Config(dir)); Check(reopened,model,true); reopened.Shutdown();
}
void PartialScanPressure(const fs::path& dir, size_t residents) {
    Model model; Add(dir,model,residents,2,0,8192,64);
    auto stamps = Bottom(dir); axiom::Database db(Config(dir,true));
    axiom::RollingSizingTestPeer::SubfractionFeeder(db,2,false);
    if (residents < 4) {
        // No competing writes/Gets: current scan savings can fund the entire
        // resident rewrite even though this source is below the old fraction.
        Require(Until([&] {
            Check(db,model,false,true);
            return db.IdleFolds()>0 && db.CompactionQuiescent() &&
                db.GetBucketIdAllocator()->GetCompleteRunsInTier(1).empty();
        }), "uncontended scans could not fund partial resident growth");
        // The source must be absorbed, but once that job releases its claim
        // the two substantial destination siblings may also coalesce in place.
        const auto count=db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size();
        const auto window=db.GetTRLMap()->GetLevelLayout()[3].cfg;
        Require(count>=1 && count<=residents && db.GetBucketIdAllocator()->NumTiers()==4 &&
            window.valueMin==12 && window.valueMax==15 && window.valueBits==2,
            "pressure growth changed capacity or depth");
    } else {
        // Full stable-value destinations retain their geometric batching;
        // pressure cannot manufacture another destination routing value.
        const auto residents_before=Bottom(dir,12,4);
        const auto end = std::chrono::steady_clock::now()+1200ms;
        while (std::chrono::steady_clock::now() < end) Check(db,model,false,true);
        // A local two-to-one feeder merge is legal; rewriting ANY of the
        // protected residents is not. Check the actual files, not job count.
        Require(Until([&] { return db.CompactionQuiescent(); }), "local feeder merge did not drain");
        const auto feeder_count=db.GetBucketIdAllocator()->GetCompleteRunsInTier(1).size();
        Require(feeder_count>=1 && feeder_count<=2 &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size()==residents,
            "pressure bypassed full-destination batching");
        Unchanged(residents_before);
    }
    Unchanged(stamps); Check(db,model,true); db.Shutdown();
}
void FirstDiskGrowth(const fs::path& dir) {
    fs::create_directory(dir);
    auto config = Config(dir,true);
    config.k_l0 = 4; config.fold_l0_min_runs = 2;
    config.fused_l0_promotion = false; config.coalesced_l0_flush = false;
    config.max_memtable_size = 1u << 20;
    { std::ofstream out(dir/"layout.meta");
      out << "format=graded-bottom-v1 k_l0=4 k_general=8 l0gens=2 active_tiers=4\n"; }
    { axiom::Database empty(config); empty.Shutdown(); }
    Model model;
    {
        std::vector<axiom::TRLMap::LevelConfig> levels;
        for (auto [lo,hi] : {std::pair<uint16_t,uint16_t>{0,3},{4,7},{8,15},{16,19},{24,25}}) {
            axiom::TRLMap::LevelConfig c; c.valueMin=lo; c.valueMax=hi;
            c.valueBits=hi-lo==7 ? 3 : hi-lo==3 ? 2 : 1;
            c.bitSpacePower=20; c.lookaheadBits=12; levels.push_back(c);
        }
        axiom::TRLMap map(levels,1,dir.string(),false,.05); map.SetInsertDeltaCap(0);
        axiom::BucketIdAllocator alloc(dir.string(),31,{{0,7},{8,15},{16,23},{24,31}});
        std::error_code ec; Require(alloc.Load(ec) && !ec,"L0 fixture load");
        uint64_t seq=1;
        auto write = [&](uint32_t tier,uint32_t window,uint64_t start,size_t count,uint8_t version) {
            auto id=alloc.AllocateBucketInTier(tier,ec,window); Require(!id.empty() && !ec,"L0 fixture allocation");
            auto number=alloc.ParseBucketId(id); map.NotifyBucketCreated(number);
            axiom::Memtable mem(64u<<20,96); const uint64_t first=seq;
            for (size_t i=0;i<count;++i) {
                const uint64_t n=i<64 ? i : start+i; auto key=Key(n); auto val=Value(n,version);
                Require(mem.Put(key.data(),key.size(),val.data(),val.size(),seq++) ==
                    axiom::Memtable::PutResult::kInserted,"L0 fixture Put"); model[n]=version;
            }
            Require(axiom::FlushMemtables({&mem},id,dir.string(),16,16,3,&map,ec,nullptr,true).has_value() && !ec,
                "L0 fixture flush");
            Require(alloc.RegisterCompactedRun(number,first,seq-1,ec) && !ec,"L0 fixture registration");
        };
        write(3,2,0,65536,1); write(3,2,65536,65536,2);
        write(2,4,300000,32768,3); write(1,8,200000,1024,4);
    }
    const auto bottom=Bottom(dir,24), reference=Bottom(dir,16,4);
    axiom::Database db(config);
    const auto old=db.GetBucketIdAllocator()->GetCompleteRunsInTier(1).back().id;
    axiom::RollingSizingTestPeer::PinAndInspect(db,old); bool pinned=true;
    try {
        for (unsigned f=0;f<3;++f) {
            for (uint64_t i=0;i<64;++i) {
                const uint64_t n=i<32 ? i : 400000+f*64+i;
                auto key=Key(n); auto value=Value(n,50+f);
                Require(!db.Put(key.data(),key.size(),value.data(),value.size()),"L0 growth Put"); model[n]=50+f;
            }
            if (f<2) db.ForceFlush(); // Two on-disk slots plus one nonempty active slot.
        }
        Require(Until([&] { Check(db,model,false,true); return axiom::RollingSizingTestPeer::Published(db,old); }),
            "scan-funded L0 generation did not grow the first disk tier");
        // Inspect this replacement while the retirement gate still holds its
        // source/destination claim. Publication precedes withdrawal of the old
        // allocator entries, so wait for that withdrawal before counting runs.
        // Once released, the same scan pressure may legally move the new tier-1
        // run into tier 2; quiescence does not preserve this intermediate shape.
        Require(Until([&] {
            const auto runs = db.GetBucketIdAllocator()->GetCompleteRunsInTier(1);
            return runs.size() == 1 && runs.front().id != old &&
                db.GetBucketIdAllocator()->GetCompleteRunsInTier(0).empty();
        }), "L0 growth created a sibling or stranded input");
        Check(db,model); Unchanged(bottom); Unchanged(reference);
        axiom::RollingSizingTestPeer::Release(db,old); pinned=false;
        Require(Until([&] { return db.CompactionQuiescent(); }),"L0 growth did not drain");
        axiom::RollingSizingTestPeer::NoTransitions(db);
        Require(db.GetBucketIdAllocator()->GetCompleteRunsInTier(0).empty(),
                "L0 growth stranded input after drain");
        Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes <= (8u<<20),"L0 growth route bound");
        Unchanged(bottom); Check(db,model,true);
    } catch (...) { if (pinned) axiom::RollingSizingTestPeer::Release(db,old); throw; }
    db.Shutdown(); config.fold_idle_ms=0;
    axiom::Database reopened(config); Check(reopened,model,true); reopened.Shutdown();
}
void Crash(const fs::path& dir, const char* hook, int expected, bool upper = false,
           bool stable_upper = false, bool singleton = false) {
    Model model; Add(dir,model,upper && !stable_upper ? (singleton ? 1 : 2) : upper ? 4 : 2,
                     singleton ? 1 : upper ? 2 : 8,0,
                     512,512,upper,stable_upper,upper && stable_upper ? 8192 : 0);
    auto stamps = Bottom(dir,upper ? 28 : 20);
    if (upper) { const auto reference = Bottom(dir,20,4); stamps.insert(stamps.end(),reference.begin(),reference.end()); }
    if (!upper) for (uint64_t n = 400000; n < 400256; ++n) model[n] = 30;
    const pid_t child = fork(); Require(child >= 0, "fork");
    if (child == 0) {
        setenv(hook,"1",1); axiom::Database db(Config(dir,upper));
        if (upper) Until([&] { Check(db,model,false,true); return false; });
        else { Trigger(db,model,0); Until([&] { return db.CompactionQuiescent(); }); }
        _exit(99);
    }
    int status = 0; Require(waitpid(child,&status,0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == expected, "crash boundary not reached");
    axiom::Database recovered(Config(dir)); Check(recovered,model,true); Unchanged(stamps); recovered.Shutdown();
}
}
int main(int argc, char** argv) {
    try {
        const bool crash_only = argc == 2 && std::string(argv[1]) == "--crash";
        const bool poll_only = argc == 2 && std::string(argv[1]) == "--poll-only";
        const bool count_only = argc == 2 && std::string(argv[1]) == "--count-progress";
        const bool bottom_only = argc == 2 && std::string(argv[1]) == "--bottom-sibling";
        const bool bottom_crash = argc == 2 && std::string(argv[1]) == "--bottom-sibling-crash";
        const bool size_distance = argc == 2 && std::string(argv[1]) == "--size-distance";
        const bool first_disk = argc == 2 && std::string(argv[1]) == "--first-disk-growth";
        Require(argc == 1 || crash_only || poll_only || count_only || bottom_only || bottom_crash || size_distance || first_disk,
                "unknown test case group");
        // Quiescence is a snapshot, not a monotonic event: another legal job
        // may start after success. A poller must return its successful sample,
        // not take a fresh sample and turn it into a spurious drain failure.
        unsigned polls = 0;
        Require(Until([&] { return ++polls == 2; }) && polls == 2,
                "poller discarded an observed success");
        if (poll_only) { std::cout << "poll success snapshot PASS\n"; return 0; }
        setenv("AXIOM_ROUTE_STREAMING","1",1); setenv("AXIOM_PRETERMINAL_FOLD","1",1);
        setenv("AXIOM_EXACT_COHORT_CARRY","1",1); setenv("AXIOM_FUSE_UPPER_COHORTS","1",1);
        std::string pattern = (fs::temp_directory_path()/"axiom-sizing-XXXXXX").string();
        Require(mkdtemp(pattern.data()) != nullptr, "mkdtemp"); const fs::path root(pattern);
        if (first_disk) {
            FirstDiskGrowth(root/"first-disk");
            fs::remove_all(root);
            std::cout << "first-disk growth, model and reopen PASS\n";
            return 0;
        }
        if (size_distance) {
            IndependentSizedResident(root/"normal-peers");
            // An output only twice the resident's size is already closer
            // by ratio than one upstream run. The old arithmetic rule
            // rewrites this resident even though an independent slot exists.
            IndependentSizedResident(root/"half-sized-peers",2048);
            fs::remove_all(root);
            std::cout << "normal-sized peers, independent progress and reopen PASS\n";
            return 0;
        }
        if (bottom_only || bottom_crash) {
            if (bottom_only) {
                SmallBottomEligibility(root/"bottom-eligibility");
                SmallBottomSibling(root/"bottom-required",false);
                SmallBottomSibling(root/"bottom-full-source",false,true);
                SmallBottomSibling(root/"bottom-scans",true);
            } else {
                CrashSmallBottomSibling(root/"bottom-pre-marker","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87);
                CrashSmallBottomSibling(root/"bottom-registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88);
                CrashSmallBottomSibling(root/"bottom-route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88);
            }
            fs::remove_all(root);
            std::cout << "bottom sibling growth/progress/recovery PASS\n";
            return 0;
        }
        if (count_only) {
            CountFullBottomMerges(root/"count-full-bottom");
            fs::remove_all(root);
            std::cout << "count-full bottom admission, completion and reopen PASS\n";
            return 0;
        }
        if (!crash_only) {
        std::cout << "rolling sizing: growth/reader/model cases\n";
        // A full feeder under a full preterminal is a count-due promotion
        // (no mass hold on required work): FullCohortPromotes covers it.
        Run(root/"fresh",2,false); Run(root/"optional",4,true);
        Run(root/"full-scan-fresh",2,true,8);
        FullCohortPromotes(root/"full-cohort-promotes");
        PartialScanPressure(root/"partial-pressure-fresh",2);
        PartialScanPressure(root/"partial-batched-stable",4);
        Run(root/"upper-fresh",2,true,0,true,false);
        Run(root/"upper-stable",4,true,0,true,true);
        Run(root/"upper-single-fresh",1,true,0,true,false,true);
        Run(root/"upper-single-stable",4,true,0,true,true,true);
        EmptyFeederCoalesces(root/"empty-feeder-coalesces");
        CountFullBottomMerges(root/"count-full-bottom");
        FirstDiskGrowth(root/"first-disk");
        } else {
        std::cout << "rolling sizing: all nine original recovery cases\n";
        Crash(root/"pre-marker","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87);
        Crash(root/"registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88);
        Crash(root/"route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88);
        Crash(root/"upper-pre-marker","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87,true,false);
        Crash(root/"upper-registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88,true,true);
        Crash(root/"upper-route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88,true,true);
        Crash(root/"single-pre-marker","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87,true,false,true);
        Crash(root/"single-registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88,true,true,true);
        Crash(root/"single-route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88,true,true,true);
        }
        fs::remove_all(root); // Only this invocation's mkdtemp fixtures.
        std::cout << "rolling sizing: four-way growth, progress, leases, reads, memory, reopen/crash PASS\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "rolling sizing: " << e.what() << '\n'; return 1; }
}
