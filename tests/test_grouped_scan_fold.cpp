#include "compaction_retirement_gate.h"
// Complete multi-tier streaming folds: real route ownership, overwrite
// visibility, fixed destination capacity, old-reader leases and recovery.
#include "bucket_id_allocator.h"
#include "database.h"
#include "flush.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom::test {
// Observe the actual worker wake boundary without timing or production hooks.
// The probe is local to the explicit coordinator call made by this test.
struct CompactionWakeProbe {
    static inline thread_local std::condition_variable* watched = nullptr;
    static inline thread_local size_t notifications = 0;
};
// Pause actual automatic coordinators at their entry boundary, before they
// can compete with an explicit coordinator call. Zero configured workers
// means AUTO; it is not a mechanism for disabling those threads.
struct CompactionStartGate {
    static inline std::mutex mutex;
    static inline std::condition_variable cv;
    static inline bool enabled=false;
    static inline size_t arrived=0;
    static void Enter() {
        std::unique_lock<std::mutex> lock(mutex);
        if (!enabled) return;
        ++arrived;
        cv.wait(lock,[] { return !enabled; });
    }
    static size_t Arrived() {
        std::lock_guard<std::mutex> lock(mutex); return arrived;
    }
    CompactionStartGate() {
        std::lock_guard<std::mutex> lock(mutex);
        if (enabled) throw std::runtime_error("overlapping coordinator gate");
        arrived=0; enabled=true;
    }
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); enabled=false; }
        cv.notify_all();
    }
    ~CompactionStartGate() { Release(); }
};
}
extern "C" int __real_pthread_setname_np(pthread_t,const char*);
extern "C" int __wrap_pthread_setname_np(pthread_t thread,const char* name) {
    const int result=__real_pthread_setname_np(thread,name);
    if (std::string(name)=="axiom-cmpct") axiom::test::CompactionStartGate::Enter();
    return result;
}
extern "C" void RealConditionNotifyAll(std::condition_variable*)
    asm("__real__ZNSt18condition_variable10notify_allEv");
extern "C" void WrappedConditionNotifyAll(std::condition_variable*)
    asm("__wrap__ZNSt18condition_variable10notify_allEv");
extern "C" void WrappedConditionNotifyAll(std::condition_variable* cv) {
    if (cv == axiom::test::CompactionWakeProbe::watched)
        ++axiom::test::CompactionWakeProbe::notifications;
    RealConditionNotifyAll(cv);
}

namespace axiom {
struct GroupedScanFoldTestPeer {
    static inline std::shared_ptr<const BucketMetadata> pinned_image;
    static bool Closing(const Database& db) {
        return db.optional_compaction_closed_.load(std::memory_order_acquire);
    }
    static bool WorkersStopped(const Database& db) {
        return db.shutdown_flag_.load(std::memory_order_acquire);
    }
    static bool WorkersJoined(const Database& db) {
        if (db.in_flight_compactions_.load() != 0 || db.active_compaction_work_.load() != 0)
            return false;
        for (const auto& worker : db.compaction_threads_) if (worker.joinable()) return false;
        return db.GetCompactionConcurrencyStats().active_range_workers == 0;
    }
    static auto HoldFinalFlush(Database& db) {
        return std::unique_lock<std::mutex>(db.wal_mutex_);
    }
    static void ArmScanPressure(Database& db) {
        // Keep an unequivocally eligible scan signal across close. The test
        // must pass because admission closed, not because telemetry decayed.
        std::lock_guard<std::mutex> lock(db.scan_fold_mutex_);
        db.scan_fold_policy_=ScanFoldPolicy{db.GetConfig().optional_compaction_mode};
        ScanFoldPolicy::Sample sample; sample.now_ns=1;
        db.scan_fold_policy_.Observe(sample);
        for (int i=0;i<2;++i) {
            sample.now_ns+=1000000000ull; sample.scans+=100000;
            sample.runs+=200000; sample.pages+=200000; sample.scan_io_pages+=200000;
            db.scan_fold_policy_.Observe(sample);
        }
        if (!db.scan_fold_policy_.Eligible()) throw std::runtime_error("test pressure not eligible");
        db.scan_fold_sample_ns_=UINT64_MAX;
    }
    static bool Eligible(Database& db) { return db.IdleFoldEligible(); }
    static bool Claim(Database& db, int tier = -1) { return db.TryCompactOneTier(tier); }
    static std::condition_variable* WorkerWake(Database& db) { return &db.compaction_cv_; }
    static bool ClaimsReleased(Database& db) {
        std::lock_guard<std::mutex> lock(db.compacting_mutex_);
        return db.compacting_ids_.empty() && db.merging_tiers_.empty() &&
            db.pending_merge_outputs_.empty() && db.in_flight_compactions_.load() == 0;
    }
    static auto L0Plan(Database& db) {
        db.last_write_activity_ns_.store(0);
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        Database::IdleL0ClosePlan plan;
        if (!db.PlanIdleL0CloseLocked(&plan)) throw std::runtime_error("missing stale L0-close plan");
        return plan;
    }
    static bool ClaimL0(Database& db,const Database::IdleL0ClosePlan& plan) {
        return db.TryCloseL0GenerationIdle(plan);
    }
    static uint64_t L0Closes(Database& db) { return db.stat_l0_closes_.load(); }
    static uint64_t L0Activity(Database& db) {
        return db.last_write_activity_ns_.load(std::memory_order_relaxed);
    }
    static void SiblingPlan(Database& db,uint32_t tier) {
        const auto plans=db.SnapshotScanFoldTopology(db.bucket_id_allocator_->NumTiers());
        if (std::none_of(plans.begin(),plans.end(),[&](const auto& p) {
                return p.same_tier && p.source_tier==tier && p.target.removed_runs==1;
            })) throw std::runtime_error("same-tier complete-cohort candidate missing");
    }
    static void SiblingOwned(Database& db,uint32_t tier) {
        std::lock_guard<std::mutex> lock(db.compacting_mutex_);
        if (!db.merging_tiers_.count(tier) || db.merging_tiers_.count(tier+1))
            throw std::runtime_error("sibling merge ownership changed the bottom");
    }
    static void Plan(Database& db, uint32_t last, bool grow = true) {
        const auto plans=db.SnapshotScanFoldTopology(last+3);
        if (std::none_of(plans.begin(),plans.end(),[&](const auto& p) {
                return p.first_source_tier==1 && p.source_tier==last && p.grow_resident == grow;
            })) throw std::runtime_error("complete multi-tier candidate missing");
    }
    static void PinAndInspect(Database& db,uint16_t id) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        if (!db.bucket_metadata_.count(id)) throw std::runtime_error("missing resident pin");
        if (pinned_image) throw std::runtime_error("overlapping test pins");
        pinned_image = db.bucket_metadata_.at(id);
        test::CompactionRetirementGate::Arm(db.config_.data_directory, pinned_image->bucket_id);
    }
    static void Release(Database&, uint16_t) {
        test::CompactionRetirementGate::Release();
        pinned_image.reset();
    }
    static bool Published(Database& db,uint16_t id) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bucket_route_redirects_.count(id) || !db.bucket_metadata_.count(id);
    }
    static void Busy(Database& db,uint32_t tier,bool busy) {
        std::lock_guard<std::mutex> lock(db.compacting_mutex_);
        if (busy) db.merging_tiers_.insert(tier); else db.merging_tiers_.erase(tier);
    }
    static void Owned(Database& db,uint32_t last) {
        std::lock_guard<std::mutex> lock(db.compacting_mutex_);
        for (uint32_t t=1;t<=last+1;++t)
            if (!db.merging_tiers_.count(t)) throw std::runtime_error("group left a tier unowned during publication");
    }
};
}

namespace {
namespace fs=std::filesystem;
using namespace std::chrono_literals;
using Model=std::map<uint64_t,uint8_t>;
void Require(bool ok,const char* why) { if (!ok) throw std::runtime_error(why); }
std::array<uint8_t,8> Key(uint64_t n) {
    std::array<uint8_t,8> k{}; for (unsigned i=0;i<8;++i) { k[7-i]=n; n>>=8; } return k;
}
std::vector<uint8_t> Value(uint64_t n,uint8_t version) {
    std::vector<uint8_t> v(n%8192==0 ? 9000 : 72+n%31,version);
    auto k=Key(n); std::copy(k.begin(),k.end(),v.begin()); return v;
}
axiom::DatabaseConfig Config(const fs::path& dir,bool optional,bool rolling=true) {
    axiom::DatabaseConfig c; c.data_directory=dir.string(); c.size_tiered=true;
    c.rolling_bottom=rolling; c.rolling_oversized_fold=rolling; c.k_l0=2; c.k_general=8; c.l0_max_generations=2;
    c.num_memtables=1; c.adaptive_memtable_shards=false; c.max_memtable_size=64u<<10;
    c.memtable_expected_entry_bytes=96; c.memtable_pipeline_budget_bytes=8u<<20;
    c.resident_pipeline_budget_bytes=96u<<20; c.num_flush_threads=1; c.num_flush_sort_threads=1;
    c.num_compaction_threads=2; c.merge_partitions=4; c.disable_wal=true;
    c.trlmap_bit_space_power=22; c.trlmap_lookahead_bits=10; c.trlmap_widen_fill_ratio=0;
    c.malloc_trim_interval_ms=0;
    // Isolate the grouped publication. Scan-only pressure now also permits a
    // smaller two-input local fold; that is a distinct, legal candidate.
    c.fold_idle_ms=optional ? 20 : 0; c.fold_min_runs=3; c.fold_l0_min_runs=0; return c;
}
uint32_t Base(uint32_t tier) { return 4+8*(tier-1); }
std::vector<axiom::TRLMap::LevelConfig> Levels(uint32_t last) {
    std::vector<axiom::TRLMap::LevelConfig> out;
    auto add=[&](uint16_t lo,uint32_t width) {
        axiom::TRLMap::LevelConfig c; c.valueMin=lo; c.valueMax=lo+width-1;
        c.valueBits=width==8 ? 3 : width==4 ? 2 : 1;
        c.bitSpacePower=22; c.lookaheadBits=10; out.push_back(c);
    };
    add(0,2); add(2,2);
    for (uint32_t t=1;t<=last+2;++t) add(Base(t),t<=last ? 8 : t==last+1 ? 4 : 2);
    return out;
}
struct Fixture {
    Model model;
    std::vector<std::pair<fs::path,struct stat>> untouched;
    uint32_t last;
    uint16_t resident=0;
    uint16_t source=0;
};
Fixture Prepare(const fs::path& dir,uint32_t last,bool gap=false,bool bad_recency=false,
                bool siblings_only=false) {
    Fixture f; f.last=last; Require(fs::create_directory(dir),"fixture directory");
    { std::ofstream out(dir/"layout.meta");
      out<<"format=graded-bottom-v1 k_l0=2 k_general=8 l0gens=2 active_tiers="<<last+3<<'\n'; }
    { axiom::TRLMap seed(Levels(last),1,dir.string(),false,.05); }
    { axiom::Database empty(Config(dir,false)); empty.Shutdown(); }
    {
        axiom::TRLMap map(Levels(last),1,dir.string(),false,.05); map.SetInsertDeltaCap(0);
        std::vector<std::pair<uint32_t,uint32_t>> ranges{{0,3}};
        for (uint32_t t=1;t<=last+2;++t) ranges.emplace_back(Base(t),Base(t)+7);
        axiom::BucketIdAllocator alloc(dir.string(),ranges.back().second,ranges);
        std::error_code ec; Require(alloc.Load(ec) && !ec,"fixture allocator load"); uint64_t seq=1;
        auto write=[&](uint32_t tier,uint32_t window,size_t count,uint8_t version) {
            const auto id=alloc.AllocateBucketInTier(tier,ec,window); Require(!id.empty() && !ec,"fixture allocate");
            const auto number=alloc.ParseBucketId(id); map.NotifyBucketCreated(number);
            axiom::Memtable mem(64u<<20,96); const uint64_t first=seq;
            for (size_t i=0;i<count;++i) {
                const uint64_t n=i<64 ? i : uint64_t{version}*1000000+i;
                auto k=Key(n); auto v=Value(n,version);
                Require(mem.Put(k.data(),k.size(),v.data(),v.size(),seq++)==axiom::Memtable::PutResult::kInserted,
                    "fixture Put"); f.model[n]=version;
            }
            Require(axiom::FlushMemtables({&mem},id,dir.string(),16,16,3,&map,ec,nullptr,true).has_value() && !ec,
                "fixture flush");
            // The negative fixture interleaves the two run-rank orders. A
            // complete physical cohort alone is not authority to merge it.
            Require(alloc.RegisterCompactedRun(number,bad_recency && tier==1 ? 1 : first,seq-1,ec) && !ec,
                "fixture register");
            if (tier==last+1) f.resident=number;
        };
        write(last+2,2,65536,1); write(last+2,2,65536,2);
        const size_t resident_records=last==3 && !gap ? 32768 : 65536;
        write(last+1,4,resident_records,3); write(last+1,4,resident_records,4);
        for (uint32_t t=last;t>=1;--t) {
            if (siblings_only) continue;
            if (gap && t==2) continue;
            const size_t count=t==1 ? 128 : t==last ? (last==3 && !gap ? 131072 : 8192) : 4096;
            write(t,8,count,static_cast<uint8_t>(8+last-t));
        }
    }
    // Bottom and the unselected older destination resident are untouched.
    for (const auto& entry:fs::directory_iterator(dir)) {
        const auto name=entry.path().filename().string();
        bool keep=false;
        for (uint32_t id:{Base(last+2),Base(last+2)+1,Base(last+1)}) {
            if (siblings_only && id==Base(last+1)) continue;
            keep=keep || name.rfind("bucket-"+std::to_string(id)+"-",0)==0;
        }
        if (!keep || entry.path().extension()!=".sst") continue;
        struct stat st{}; Require(::stat(entry.path().c_str(),&st)==0,"fixture stat");
        f.untouched.emplace_back(entry.path(),st);
    }
    Require(!f.untouched.empty(),"fixture witnesses missing"); return f;
}
uint32_t PromotionBase(uint32_t tier,uint32_t last,bool rolling) {
    if (rolling) return Base(tier);
    if (tier == last) return 4;
    if (tier == last + 1) return 12;
    if (tier == last + 2) return 20;
    return 23 + 8 * (last - tier - 1);
}
Fixture PreparePromotion(const fs::path& dir,uint32_t last,bool rolling,
                         bool resident=false,bool gap=false,bool bad_recency=false,
                         bool bad_destination=false) {
    Fixture f; f.last=last;
    Require(fs::create_directory(dir),"promotion fixture directory");
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add=[&](uint16_t lo,uint32_t width) {
        axiom::TRLMap::LevelConfig c;
        c.valueMin=lo; c.valueMax=lo+width-1;
        c.valueBits=width==8 ? 3 : width==4 ? 2 : width==2 ? 1 : 0;
        c.bitSpacePower=22; c.lookaheadBits=10; levels.push_back(c);
    };
    if (rolling) {
        levels=Levels(last);
        { std::ofstream out(dir/"layout.meta");
          out<<"format=graded-bottom-v1 k_l0=2 k_general=8 l0gens=2 active_tiers="<<last+3<<'\n'; }
        { axiom::TRLMap seed(levels,1,dir.string(),false,.05); }
    } else {
        add(0,2); add(2,2); add(4,4); add(12,2); add(20,1);
    }
    { axiom::Database empty(Config(dir,false,rolling)); empty.Shutdown(); }
    std::vector<uint32_t> untouched_ids;
    {
        axiom::TRLMap map(levels,1,dir.string(),false,.05);
        if (!rolling) {
            // The authoritative append log creates the actual graded front;
            // changing only the fixture's tier numbers would be invalid.
            for (uint32_t t=1;t<last;++t) {
                auto extra=levels.front();
                extra.valueMin=23+8*(t-1); extra.valueMax=extra.valueMin+7; extra.valueBits=3;
                Require(map.AddLevel(extra),"promotion fixture front append");
            }
        }
        map.SetInsertDeltaCap(0);
        std::vector<std::pair<uint32_t,uint32_t>> ranges{{0,3}};
        uint32_t highest=3;
        for (uint32_t t=1;t<=last+2;++t) {
            const auto base=PromotionBase(t,last,rolling);
            const auto end=base+(!rolling && t==last+2 ? 2u : 7u);
            ranges.emplace_back(base,end); highest=std::max(highest,end);
        }
        axiom::BucketIdAllocator alloc(dir.string(),highest,ranges);
        std::error_code ec; Require(alloc.Load(ec) && !ec,"promotion fixture allocator");
        uint64_t seq=1;
        auto write=[&](uint32_t tier,size_t count,uint8_t version,bool keep) {
            const uint32_t window=rolling ? (tier<=last ? 8u : tier==last+1 ? 4u : 2u)
                : tier<last ? 8u : tier==last ? 4u : tier==last+1 ? 2u : 1u;
            const auto id=alloc.AllocateBucketInTier(tier,ec,window);
            Require(!id.empty() && !ec,"promotion fixture allocation");
            const auto number=alloc.ParseBucketId(id); map.NotifyBucketCreated(number);
            axiom::Memtable mem(16u<<20,96); const auto first=seq;
            for (size_t i=0;i<count;++i) {
                const uint64_t n=i<64 ? i : uint64_t{version}*1000000+i;
                const auto key=Key(n); const auto value=Value(n,version);
                Require(mem.Put(key.data(),key.size(),value.data(),value.size(),seq++)==
                    axiom::Memtable::PutResult::kInserted,"promotion fixture Put");
                f.model[n]=version;
            }
            Require(axiom::FlushMemtables({&mem},id,dir.string(),16,16,3,&map,ec,nullptr,true).has_value() &&
                    !ec,"promotion fixture flush");
            Require(alloc.RegisterCompactedRun(number,bad_recency && tier==1 ? 1 : first,
                    bad_destination && tier==last+1 ? 1000000000ull : seq-1,ec) &&
                    !ec,"promotion fixture registration");
            if (tier==1) f.source=number;
            if (keep) untouched_ids.push_back(number);
        };
        write(last+2,16384,1,true);
        if (resident) write(last+1,32768,2,true);
        write(last,4096,8,false); write(last,4096,9,false);
        for (uint32_t t=last;t-- >1;) {
            if (gap && t==2) continue;
            write(t,128,static_cast<uint8_t>(10+last-t),false);
        }
    }
    for (const auto& entry:fs::directory_iterator(dir)) {
        if (entry.path().extension()!=".sst") continue;
        const auto name=entry.path().filename().string();
        if (std::none_of(untouched_ids.begin(),untouched_ids.end(),[&](uint32_t id) {
                return name.rfind("bucket-"+std::to_string(id)+"-",0)==0;
            })) continue;
        struct stat st{}; Require(::stat(entry.path().c_str(),&st)==0,"promotion witness stat");
        f.untouched.emplace_back(entry.path(),st);
    }
    Require(f.source!=0 && !f.untouched.empty(),"promotion source/witness missing");
    return f;
}
void Unchanged(const Fixture& f) {
    for (const auto& [path,old]:f.untouched) {
        struct stat now{}; Require(::stat(path.c_str(),&now)==0 && now.st_ino==old.st_ino &&
            now.st_size==old.st_size && now.st_mtim.tv_sec==old.st_mtim.tv_sec &&
            now.st_mtim.tv_nsec==old.st_mtim.tv_nsec,"nonparticipant rewritten");
    }
}
void Scan(axiom::Database& db) {
    const auto k=Key(0); std::error_code ec; std::vector<axiom::Database::ScanRecord> rows;
    Require(db.Scan(k.data(),k.size(),300,rows,ec) && !ec && rows.size()==300,"scan failed");
}
void Check(axiom::Database& db,const Model& model) {
    const auto k=Key(0); std::error_code ec; std::vector<axiom::Database::ScanRecord> rows;
    Require(db.Scan(k.data(),k.size(),model.size()+1,rows,ec) && !ec && rows.size()==model.size(),"scan cardinality");
    auto expected=model.begin();
    for (const auto& row:rows) {
        const auto key=Key(expected->first);
        Require(row.key==std::vector<uint8_t>(key.begin(),key.end()) && row.value==Value(expected->first,expected->second),
            "scan ordering/overwrite visibility"); ++expected;
    }
    for (const auto& [n,v]:model) {
        if (n>=64 && n%997) continue;
        auto key=Key(n); std::vector<uint8_t> value;
        Require(db.Get(key.data(),key.size(),value,ec) && !ec && value==Value(n,v),"point overwrite visibility");
    }
}
template<class F> bool Until(F f) {
    const auto end=std::chrono::steady_clock::now()+25s;
    for (;;) {
        if (f()) return true;
        if (std::chrono::steady_clock::now()>=end) return false;
        std::this_thread::sleep_for(1ms);
    }
}
void ClosePaused(axiom::Database& db,axiom::test::CompactionStartGate& coordinators) {
    auto close=std::async(std::launch::async,[&] { db.Shutdown(); });
    try {
        Require(Until([&] { return axiom::GroupedScanFoldTestPeer::WorkersStopped(db); }),
                "ordinary close did not reach coordinator join");
        coordinators.Release();
        Require(close.wait_for(25s)==std::future_status::ready,"paused coordinator failed to join");
        close.get();
    } catch (...) {
        coordinators.Release();
        if (close.valid()) close.wait();
        throw;
    }
}
void RunPromotion(const fs::path& dir,uint32_t last,bool rolling,
                  bool resident=false,bool gap=false) {
    const auto f=PreparePromotion(dir,last,rolling,resident,gap);
    auto config=Config(dir,true,rolling); config.num_compaction_threads=1;
    // Destruction releases the worker before destroying its Database, even
    // if a fixture assertion throws before the explicit Shutdown below.
    std::unique_ptr<axiom::Database> owner;
    axiom::test::CompactionStartGate coordinators;
    owner=std::make_unique<axiom::Database>(config); auto& db=*owner;
    Require(Until([] { return axiom::test::CompactionStartGate::Arrived()==1; }),
            "automatic coordinator did not reach entry barrier");
    auto* alloc=db.GetBucketIdAllocator();
    axiom::GroupedScanFoldTestPeer::Plan(db,last,false);
    const auto layout=db.GetTRLMap()->GetLevelLayout();
    Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"point/idle demand admitted grouped promotion");
    axiom::GroupedScanFoldTestPeer::ArmScanPressure(db);
    // With a resident, a distinct legal resident fold can still run when the
    // group is blocked. Rejection fixtures use an empty destination to isolate
    // the grouped job; the resident case below checks selection and retention.
    if (!resident) {
        const uint32_t held_tier=gap ? 2u : 1u;
        axiom::GroupedScanFoldTestPeer::Busy(db,held_tier,true);
        Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"promotion bypassed intervening tier owner");
        axiom::GroupedScanFoldTestPeer::Busy(db,held_tier,false);
        std::error_code error;
        // A registered incremental output is physical but not yet complete.
        // An ID reservation alone is not a physical run in the allocator.
        for (uint32_t tier:{1u,last}) {
            const auto physical_before=alloc->GetPhysicalRunCountInTier(tier);
            const auto held=alloc->AllocateBucketInTier(tier,error);
            Require(!held.empty() && !error,"partial-cohort fixture allocation");
            const auto id=alloc->ParseBucketId(held);
            Require(alloc->RegisterCompactedRun(id,1000000,1000001,error,false) && !error &&
                    alloc->GetPhysicalRunCountInTier(tier)==physical_before+1 &&
                    alloc->GetCompleteRunsInTier(tier).size()==physical_before,
                    "fixture did not publish an incomplete physical run");
            Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"promotion consumed partial source cohort");
            Require(alloc->RemoveRun(id,error) && !error,"partial-cohort fixture removal");
        }
        std::vector<uint32_t> held_output;
        for (;;) {
            const auto id=alloc->AllocateBucketInTier(last+1,error);
            if (id.empty()) break;
            held_output.push_back(alloc->ParseBucketId(id));
        }
        Require(!held_output.empty() && error==std::errc::resource_unavailable_try_again,
                "promotion output dependency not held");
        Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"promotion expanded a full destination");
        for (const auto id:held_output) alloc->ReleaseBucket(id);
        Require(axiom::GroupedScanFoldTestPeer::ClaimsReleased(db),"declined promotion retained ownership");
    }
    Check(db,f.model); Unchanged(f);
    axiom::GroupedScanFoldTestPeer::PinAndInspect(db,f.source); bool pinned=true;
    auto merge=std::async(std::launch::async,[&] { return axiom::GroupedScanFoldTestPeer::Claim(db); });
    try {
        Require(Until([&] { return axiom::GroupedScanFoldTestPeer::Published(db,f.source); }),
                "ordinary grouped publication did not complete");
        Require(merge.wait_for(0ms)==std::future_status::timeout,"group ignored held source-reader generation");
        axiom::GroupedScanFoldTestPeer::Owned(db,last);
        Check(db,f.model); Unchanged(f);
        const auto during=db.GetTRLMap()->GetLevelLayout();
        Require(layout.size()==during.size(),"ordinary grouping changed depth");
        for (size_t i=0;i<layout.size();++i)
            Require(layout[i].cfg.valueBits==during[i].cfg.valueBits &&
                    layout[i].cfg.valueMin==during[i].cfg.valueMin &&
                    layout[i].cfg.valueMax==during[i].cfg.valueMax,
                    "ordinary grouping changed route capacity");
        axiom::GroupedScanFoldTestPeer::Release(db,f.source); pinned=false;
        Require(merge.wait_for(25s)==std::future_status::ready && merge.get(),"ordinary group failed to drain");
        Require(axiom::GroupedScanFoldTestPeer::ClaimsReleased(db),"ordinary group retained claims");
        for (uint32_t t=1;t<=last;++t)
            Require(alloc->GetPhysicalRunCountInTier(t)==0,"ordinary group stranded a complete upper run");
        Require(alloc->GetCompleteRunsInTier(last+1).size()==1+static_cast<size_t>(resident) &&
                alloc->NumTiers()==last+3,"ordinary group changed output count/depth");
        const auto memory=db.GetRouteTransientMemoryStats();
        Require(memory.gate_reserved_peak_bytes<=(8u<<20) && memory.gate_reserved_live_bytes==0,
                "ordinary grouping expanded or retained routing workspace");
        Check(db,f.model); Unchanged(f);
    } catch (...) {
        if (pinned) axiom::GroupedScanFoldTestPeer::Release(db,f.source);
        if (merge.valid()) merge.wait();
        throw;
    }
    ClosePaused(db,coordinators);
    config.fold_idle_ms=0;
    std::unique_ptr<axiom::Database> reopened;
    axiom::test::CompactionStartGate reopened_coordinators;
    reopened=std::make_unique<axiom::Database>(config);
    Check(*reopened,f.model); Unchanged(f); ClosePaused(*reopened,reopened_coordinators);
}
void PromotionBadRecency(const fs::path& dir,bool rolling,bool destination=false) {
    const auto f=PreparePromotion(dir,2,rolling,destination,false,!destination,destination);
    auto config=Config(dir,true,rolling); config.num_compaction_threads=1;
    std::unique_ptr<axiom::Database> owner;
    axiom::test::CompactionStartGate coordinators;
    owner=std::make_unique<axiom::Database>(config); auto& db=*owner;
    axiom::GroupedScanFoldTestPeer::ArmScanPressure(db);
    Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"ordinary grouping accepted interleaved run ranks");
    Require(axiom::GroupedScanFoldTestPeer::ClaimsReleased(db) &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(1).size()==1 &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(2).size()==2,
            "failed recency check changed ownership or sources");
    Unchanged(f); ClosePaused(db,coordinators);
}
void CrashPromotion(const fs::path& dir,bool rolling,const char* hook,int expected) {
    const auto f=PreparePromotion(dir,2,rolling);
    const pid_t child=fork(); Require(child>=0,"promotion crash fork");
    if (child==0) {
        setenv(hook,"1",1);
        auto config=Config(dir,true,rolling); config.num_compaction_threads=1;
        std::unique_ptr<axiom::Database> owner;
        axiom::test::CompactionStartGate coordinators;
        owner=std::make_unique<axiom::Database>(config); auto& db=*owner;
        axiom::GroupedScanFoldTestPeer::ArmScanPressure(db);
        axiom::GroupedScanFoldTestPeer::Claim(db); _exit(99);
    }
    int status=0;
    Require(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==expected,
            "ordinary group crash boundary not reached");
    auto config=Config(dir,false,rolling); config.num_compaction_threads=1;
    axiom::Database recovered(config); Check(recovered,f.model); Unchanged(f); recovered.Shutdown();
}
void Run(const fs::path& dir,uint32_t last,bool gap=false) {
    const auto f=Prepare(dir,last,gap); auto config=Config(dir,true);
    config.fold_min_runs=last+1-static_cast<uint32_t>(gap);
    axiom::Database db(config);
    axiom::GroupedScanFoldTestPeer::Plan(db,last);
    const auto window=db.GetTRLMap()->GetLevelLayout()[last+2].cfg;
    const auto point_end=std::chrono::steady_clock::now()+450ms;
    while (std::chrono::steady_clock::now()<point_end) {
        auto key=Key(1); std::error_code ec; std::vector<uint8_t> value;
        Require(db.Get(key.data(),key.size(),value,ec) && !ec,"point pressure");
    }
    Require(db.IdleFolds()==0,"point-only grouping");
    // Busy intervening tiers cannot be bypassed, even when physically empty.
    axiom::GroupedScanFoldTestPeer::Busy(db,gap ? 2 : 1,true);
    const auto busy_end=std::chrono::steady_clock::now()+500ms;
    while (std::chrono::steady_clock::now()<busy_end) Scan(db);
    Require(db.IdleFolds()==0,"group bypassed intervening tier owner");
    axiom::GroupedScanFoldTestPeer::Busy(db,gap ? 2 : 1,false);
    axiom::GroupedScanFoldTestPeer::PinAndInspect(db,f.resident); bool pinned=true;
    try {
        Require(Until([&] { Scan(db); return axiom::GroupedScanFoldTestPeer::Published(db,f.resident); }),
            "grouped publication did not complete");
        axiom::GroupedScanFoldTestPeer::Owned(db,last);
        Check(db,f.model); Unchanged(f);
        const auto after=db.GetTRLMap()->GetLevelLayout()[last+2].cfg;
        Require(window.valueBits==after.valueBits && window.valueMin==after.valueMin && window.valueMax==after.valueMax,
            "grouping changed destination capacity");
        axiom::GroupedScanFoldTestPeer::Release(db,f.resident); pinned=false;
        Require(Until([&] { return db.CompactionQuiescent(); }),"group claim did not drain");
        for (uint32_t t=1;t<=last;++t)
            Require(db.GetBucketIdAllocator()->GetPhysicalRunCountInTier(t)==0,"group left a source run");
        Require(db.GetBucketIdAllocator()->GetCompleteRunsInTier(last+1).size()==2 &&
                db.GetBucketIdAllocator()->NumTiers()==last+3,"group changed run count/depth");
        Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes<=(8u<<20),"route budget expanded");
        Check(db,f.model); Unchanged(f);
    } catch (...) { if (pinned) axiom::GroupedScanFoldTestPeer::Release(db,f.resident); throw; }
    db.Shutdown(); axiom::Database reopened(Config(dir,false)); Check(reopened,f.model); reopened.Shutdown();
}
void BadRecency(const fs::path& dir) {
    const auto f=Prepare(dir,2,false,true); axiom::Database db(Config(dir,true));
    const auto end=std::chrono::steady_clock::now()+750ms;
    while (std::chrono::steady_clock::now()<end) Scan(db);
    Require(db.IdleFolds()==0 && db.GetBucketIdAllocator()->GetPhysicalRunCountInTier(1)==1 &&
        db.GetBucketIdAllocator()->GetPhysicalRunCountInTier(2)==1,"unsafe run-rank interleaving grouped");
    Unchanged(f); db.Shutdown();
}
void Siblings(const fs::path& dir) {
    const auto f=Prepare(dir,2,false,false,true); auto config=Config(dir,true); config.fold_min_runs=2;
    axiom::Database db(config); constexpr uint32_t tier=3;
    axiom::GroupedScanFoldTestPeer::SiblingPlan(db,tier);
    const auto before=db.GetTRLMap()->GetLevelLayout();
    const auto point_end=std::chrono::steady_clock::now()+450ms;
    while (std::chrono::steady_clock::now()<point_end) {
        auto key=Key(1); std::error_code ec; std::vector<uint8_t> value;
        Require(db.Get(key.data(),key.size(),value,ec) && !ec,"sibling point pressure");
    }
    Require(db.IdleFolds()==0,"point-only sibling rewrite");
    axiom::GroupedScanFoldTestPeer::Busy(db,tier,true);
    const auto busy_end=std::chrono::steady_clock::now()+500ms;
    while (std::chrono::steady_clock::now()<busy_end) Scan(db);
    Require(db.IdleFolds()==0,"sibling merge bypassed tier owner");
    axiom::GroupedScanFoldTestPeer::PinAndInspect(db,f.resident); bool pinned=true;
    axiom::GroupedScanFoldTestPeer::Busy(db,tier,false);
    try {
        Require(Until([&] { Scan(db); return axiom::GroupedScanFoldTestPeer::Published(db,f.resident); }),
            "sibling output publication did not complete");
        axiom::GroupedScanFoldTestPeer::SiblingOwned(db,tier);
        Check(db,f.model); Unchanged(f);
        const auto during=db.GetTRLMap()->GetLevelLayout();
        Require(before.size()==during.size(),"sibling coalescence changed depth");
        for (size_t i=0;i<before.size();++i)
            Require(before[i].cfg.valueMin==during[i].cfg.valueMin &&
                before[i].cfg.valueMax==during[i].cfg.valueMax && before[i].cfg.valueBits==during[i].cfg.valueBits,
                "sibling coalescence changed tier capacity");
        Require(db.GetTRLMap()->GetLevelPackedEntryCount(4)>0,"sibling output level was reset");
        axiom::GroupedScanFoldTestPeer::Release(db,f.resident); pinned=false;
        Require(Until([&] { return db.CompactionQuiescent(); }),"sibling claim did not drain");
        Require(db.GetBucketIdAllocator()->GetCompleteRunsInTier(tier).size()==1 &&
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(tier+1).size()==2 &&
            db.GetBucketIdAllocator()->NumTiers()==5,"sibling count/capacity/depth mismatch");
        Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes<=(8u<<20),"sibling route budget expanded");
        Check(db,f.model); Unchanged(f);
    } catch (...) { if (pinned) axiom::GroupedScanFoldTestPeer::Release(db,f.resident); throw; }
    db.Shutdown(); axiom::Database reopened(Config(dir,false)); Check(reopened,f.model); Unchanged(f); reopened.Shutdown();
}
void CloseRejectsSiblings(const fs::path& dir,bool sharing,bool wal) {
    auto f=Prepare(dir,2,false,false,true); auto config=Config(dir,true);
    config.fold_min_runs=2; config.page_cache_bytes=64u<<10;
    config.page_cache_share_pipeline=sharing; config.disable_wal=!wal;
    {
        axiom::Database db(config);
        Require(!axiom::GroupedScanFoldTestPeer::Closing(db),"fresh database starts closing");
        axiom::GroupedScanFoldTestPeer::SiblingPlan(db,3);
        // Leave both an overwrite and a new key in the final partial memtable.
        for (uint64_t n:{uint64_t{1},uint64_t{99000001}}) {
            const auto key=Key(n); const auto value=Value(n,22);
            Require(!db.Put(key.data(),key.size(),value.data(),value.size()),"close-tail Put");
            f.model[n]=22;
        }
        std::future<void> close;
        {
            // Shutdown must publish the admission boundary BEFORE waiting on
            // final-flush ownership. No timing/sleep race decides this test.
            auto final_flush=axiom::GroupedScanFoldTestPeer::HoldFinalFlush(db);
            close=std::async(std::launch::async,[&] { db.Shutdown(); });
            Require(Until([&] { return axiom::GroupedScanFoldTestPeer::Closing(db); }),
                    "close did not disable admission before final-flush wait");
            Require(!axiom::GroupedScanFoldTestPeer::WorkersStopped(db),"close stopped workers before draining");
            axiom::GroupedScanFoldTestPeer::ArmScanPressure(db);
            Require(!axiom::GroupedScanFoldTestPeer::Eligible(db),"scan pressure reopened admission during close");
            Require(!axiom::GroupedScanFoldTestPeer::Claim(db),"close admitted a new sibling merge");
            Require(db.IdleFolds()==0 && db.GetBucketIdAllocator()->GetCompleteRunsInTier(3).size()==2,
                    "close changed the resting sibling cohort");
        }
        Require(close.wait_for(25s)==std::future_status::ready,"close-tail flush did not finish");
        close.get(); db.BeginShutdown(); db.Shutdown(); // Both lifecycle boundaries are idempotent.
        Require(db.IdleFolds()==0 && db.GetBucketIdAllocator()->GetCompleteRunsInTier(3).size()==2,
                "optional work admitted while final flush drained");
        Require(db.GetMemtablePipelineStats().current_reserved_bytes==0,"close leaked pipeline reservation");
    }
    config.fold_idle_ms=0;
    axiom::Database reopened(config);
    Require(!axiom::GroupedScanFoldTestPeer::Closing(reopened),"close admission state persisted across reopen");
    Check(reopened,f.model); Unchanged(f); reopened.Shutdown();
}

void CloseL0(const fs::path& dir,bool required,bool wal) {
    auto config=Config(dir,true); config.k_l0=4; config.fold_l0_min_runs=2;
    config.fold_min_runs=2; config.disable_wal=!wal;
    Model model;
    {
        axiom::Database db(config);
        const unsigned disk_sets=required ? 3 : 2;
        for (unsigned batch=0;batch<=disk_sets;++batch) {
            for (unsigned i=0;i<16;++i) {
                const uint64_t n=1000000+batch*16+i;
                const auto key=Key(n); const auto value=Value(n,23);
                Require(!db.Put(key.data(),key.size(),value.data(),value.size()),"L0-close fixture Put");
                model[n]=23;
            }
            if (batch<disk_sets) db.ForceFlush();
        }
        Require(!axiom::GroupedScanFoldTestPeer::Closing(db),"ordinary ForceFlush closed optional admission");
        const auto stale_plan=axiom::GroupedScanFoldTestPeer::L0Plan(db);
        // Model a caller beginning close before diagnostics/sampler joins.
        // The stored plan predates close; it must fail the claim-side recheck.
        db.BeginShutdown(); db.BeginShutdown();
        axiom::GroupedScanFoldTestPeer::ArmScanPressure(db);
        Require(!axiom::GroupedScanFoldTestPeer::ClaimL0(db,stale_plan),"stale optional L0 plan crossed close");
        Require(axiom::GroupedScanFoldTestPeer::L0Closes(db)==0,"close voluntarily sealed L0");
        db.Shutdown();
        Require(db.IdleFolds()==0 && axiom::GroupedScanFoldTestPeer::L0Closes(db)==0,
                "required drain used new optional work");
        const auto memory=db.GetMemtableMemoryStats();
        Require(memory.active_sets==0 && memory.immutable_sets==0 && memory.prepared_sets==0 &&
                db.GetMemtablePipelineStats().current_reserved_bytes==0,
                "close left a memory generation unflushed or reserved");
        Require(axiom::GroupedScanFoldTestPeer::WorkersJoined(db),
                "close returned before admitted compaction owners joined");
    }
    config.fold_idle_ms=0;
    axiom::Database reopened(config); Check(reopened,model); reopened.Shutdown();
}

void CloseDrainsClaimedSibling(const fs::path& dir) {
    const auto f=Prepare(dir,2,false,false,true); auto config=Config(dir,true); config.fold_min_runs=2;
    axiom::Database db(config);
    axiom::GroupedScanFoldTestPeer::PinAndInspect(db,f.resident); bool pinned=true;
    std::future<void> close;
    try {
        Require(Until([&] { Scan(db); return axiom::GroupedScanFoldTestPeer::Published(db,f.resident); }),
                "pre-close sibling job did not publish");
        axiom::GroupedScanFoldTestPeer::SiblingOwned(db,3);
        Check(db,f.model);
        close=std::async(std::launch::async,[&] { db.Shutdown(); });
        Require(Until([&] { return axiom::GroupedScanFoldTestPeer::Closing(db); }),"close boundary missing");
        Require(close.wait_for(0ms)==std::future_status::timeout && !db.CompactionQuiescent(),
                "close bypassed an admitted job's outstanding directory sync");
        Require(db.IdleFolds()==1,"close admitted another optional job");
        axiom::GroupedScanFoldTestPeer::Release(db,f.resident); pinned=false;
        Require(close.wait_for(25s)==std::future_status::ready,"admitted sibling failed to drain during close");
        close.get();
        Require(db.GetBucketIdAllocator()->GetCompleteRunsInTier(3).size()==1 &&
                db.GetBucketIdAllocator()->GetCompleteRunsInTier(4).size()==2,
                "close canceled the admitted sibling or rewrote bottom");
        Require(db.GetRouteTransientMemoryStats().gate_reserved_peak_bytes<=(8u<<20),"close expanded route memory");
    } catch (...) { if (pinned) axiom::GroupedScanFoldTestPeer::Release(db,f.resident); throw; }
    Unchanged(f);
    axiom::Database reopened(Config(dir,false)); Check(reopened,f.model); Unchanged(f); reopened.Shutdown();
}
void Crash(const fs::path& dir,const char* hook,int expected,bool siblings=false) {
    const auto f=Prepare(dir,2,false,false,siblings); const pid_t pid=fork(); Require(pid>=0,"fork");
    if (pid==0) {
        setenv(hook,"1",1); auto config=Config(dir,true); if (siblings) config.fold_min_runs=2;
        axiom::Database db(config);
        Until([&] { Scan(db); return false; }); _exit(99);
    }
    int status=0; Require(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==expected,
        "grouped crash boundary not reached");
    axiom::Database recovered(Config(dir,false)); Check(recovered,f.model); Unchanged(f); recovered.Shutdown();
}
void FailedAdmission(const fs::path& dir) {
    const auto fixture = Prepare(dir, 2);
    auto config = Config(dir, false);
    // Optional work is disabled and all cohorts are below required triggers;
    // only the explicit manual claim can run this fixture's upper merge.
    config.num_compaction_threads = 1;
    axiom::Database db(config);
    auto* allocator = db.GetBucketIdAllocator();
    std::vector<uint32_t> reserved;
    std::error_code error;
    for (;;) {
        const auto id = allocator->AllocateBucketInTier(2, error);
        if (id.empty()) break;
        reserved.push_back(allocator->ParseBucketId(id));
    }
    Require(!reserved.empty() && error == std::errc::resource_unavailable_try_again,
            "fixture did not hold the output allocation dependency");
    using Probe = axiom::test::CompactionWakeProbe;
    struct Watch {
        explicit Watch(axiom::Database& db) {
            Probe::watched = axiom::GroupedScanFoldTestPeer::WorkerWake(db);
            Probe::notifications = 0;
        }
        ~Watch() { Probe::watched = nullptr; }
    } watch(db);
    Require(!axiom::GroupedScanFoldTestPeer::Claim(db, 1), "blocked output was admitted");
    Require(axiom::GroupedScanFoldTestPeer::ClaimsReleased(db), "failed admission retained a claim");
    Require(Probe::notifications == 0, "failed admission woke idle coordinators without progress");
    Check(db, fixture.model);
    for (auto id : reserved) allocator->ReleaseBucket(id);
    const auto l0_activity = axiom::GroupedScanFoldTestPeer::L0Activity(db);
    Require(axiom::GroupedScanFoldTestPeer::Claim(db, 1), "released output dependency failed to progress");
    Require(axiom::GroupedScanFoldTestPeer::L0Activity(db) == l0_activity,
            "upper disk merge reset the unrelated L0 quiet timer");
    Require(Probe::notifications != 0, "successful merge did not wake idle coordinators");
    Require(axiom::GroupedScanFoldTestPeer::ClaimsReleased(db), "successful merge retained a claim");
    Check(db, fixture.model); Unchanged(fixture); db.Shutdown();
    axiom::Database reopened(config); Check(reopened, fixture.model); reopened.Shutdown();
}
}
int main(int argc,char** argv) {
    try {
        unsigned polls=0;
        Require(Until([&] { return ++polls==2; }) && polls==2,
                "poller discarded an observed success");
        setenv("AXIOM_ROUTE_STREAMING","1",1); setenv("AXIOM_PRETERMINAL_FOLD","1",1);
        setenv("AXIOM_EXACT_COHORT_CARRY","1",1); setenv("AXIOM_FUSE_UPPER_COHORTS","1",1);
        std::string pattern=(fs::temp_directory_path()/"axiom-grouped-XXXXXX").string();
        Require(mkdtemp(pattern.data())!=nullptr,"mkdtemp"); const fs::path root(pattern);
        if (argc==2 && std::string(argv[1])=="--promotion") {
            setenv("AXIOM_FUSE_UPPER_COHORTS","0",1);
            for (const bool rolling:{false,true}) {
                const std::string prefix=rolling ? "rolling-" : "graded-";
                RunPromotion(root/(prefix+"empty-destination"),2,rolling);
                RunPromotion(root/(prefix+"resident-untouched"),2,rolling,true);
                RunPromotion(root/(prefix+"empty-intervening"),3,rolling,false,true);
                PromotionBadRecency(root/(prefix+"bad-recency"),rolling);
                PromotionBadRecency(root/(prefix+"bad-destination-recency"),rolling,true);
                CrashPromotion(root/(prefix+"before-registration"),rolling,
                    "AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87);
                CrashPromotion(root/(prefix+"after-registration"),rolling,
                    "AXIOM_CRASH_AFTER_UPPER_FUSION_SEAL",88);
                CrashPromotion(root/(prefix+"after-route-finish"),rolling,
                    "AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88);
            }
            fs::remove_all(root);
            std::cout<<"ordinary grouped promotion: both geometries, ownership, capacity, reader leases, model and recovery PASS\n";
            return 0;
        }
        if (argc==2 && std::string(argv[1])=="--admission") {
            FailedAdmission(root/"failed-admission");
            fs::remove_all(root);
            std::cout<<"compaction admission: no-progress wake suppression, claim release, progress, model and reopen PASS\n";
            return 0;
        }
        if (argc==2 && std::string(argv[1])=="--close") {
            CloseRejectsSiblings(root/"close-off",false,false);
            CloseRejectsSiblings(root/"close-on-wal",true,true);
            CloseL0(root/"close-stale-l0",false,false);
            CloseL0(root/"close-required-l0-wal",true,true);
            CloseDrainsClaimedSibling(root/"close-admitted");
            fs::remove_all(root);
            std::cout<<"close admission: optional siblings/stale L0 rejected; required drain, leases, sharing, WAL and reopen PASS\n";
            return 0;
        }
        if (argc==2 && std::string(argv[1])=="--siblings") {
            Siblings(root/"siblings");
            Crash(root/"sibling-pre-registration","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87,true);
            Crash(root/"sibling-registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88,true);
            Crash(root/"sibling-route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88,true);
            fs::remove_all(root);
            std::cout<<"sibling scan fold: model, owner, leases, capacity, memory, recovery PASS\n";
            return 0;
        }
        Run(root/"two",2); Run(root/"three",3); Run(root/"empty-intervening",3,true);
        BadRecency(root/"bad-recency");
        Crash(root/"pre-registration","AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION",87);
        Crash(root/"registered","AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION",88);
        Crash(root/"route-finish","AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH",88);
        fs::remove_all(root); // Exactly this invocation's temporary fixtures.
        std::cout<<"grouped scan fold: ownership, capacity, recency, leases, memory and recovery PASS\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"grouped scan fold: "<<e.what()<<'\n'; return 1; }
}
