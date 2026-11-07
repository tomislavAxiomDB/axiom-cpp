// Built against pinned main@2acfe68 and the current qualified archive.
// Native legacy key space is intentional: that main predates public CF APIs.
#include "database.h"
#ifdef AXIOM_UPGRADE_READER
#include "db_options.h"
#endif
#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <unistd.h>

#ifdef AXIOM_UPGRADE_INTERRUPT_WRAPPER
// Test-only GNU ld wrapper for the pinned producer's exact public member ABI.
// The archived producer library is unchanged. Intercept the registration used
// by ordinary and fragment outputs, without enabling another compaction policy.
extern "C" bool __real__ZN5axiom17BucketIdAllocator20RegisterCompactedRunEjmmRSt10error_codebSt8optionalItE(
    axiom::BucketIdAllocator*, uint32_t, uint64_t, uint64_t, std::error_code&,
    bool, std::optional<uint16_t>);
extern "C" void __real__ZN5axiom17BucketIdAllocator16NotifyL0CompleteEj(
    axiom::BucketIdAllocator*, uint32_t);
namespace {
std::atomic<int> interrupt_phase{0};
[[noreturn]] void RegistrationCrash(int phase, uint32_t id, uint64_t first,
                                  uint64_t last, bool complete) {
    std::cout << "INTERRUPT HIT " << nlohmann::json{{"phase", phase == 1 ? "before" : "after"},
        {"bucket", id}, {"min_seq", first}, {"max_seq", last}, {"complete", complete}}.dump()
        << std::endl;
    ::_exit(phase == 1 ? 87 : 88);
}
}
extern "C" bool __wrap__ZN5axiom17BucketIdAllocator20RegisterCompactedRunEjmmRSt10error_codebSt8optionalItE(
    axiom::BucketIdAllocator* allocator, uint32_t id, uint64_t first, uint64_t last,
    std::error_code& error, bool complete, std::optional<uint16_t> route) {
    int expected = 1;
    if (interrupt_phase.compare_exchange_strong(expected, 0))
        RegistrationCrash(1, id, first, last, complete);
    const bool result = __real__ZN5axiom17BucketIdAllocator20RegisterCompactedRunEjmmRSt10error_codebSt8optionalItE(
        allocator, id, first, last, error, complete, route);
    expected = 2;
    if (result && interrupt_phase.compare_exchange_strong(expected, 0))
        RegistrationCrash(2, id, first, last, complete);
    return result;
}
extern "C" void __wrap__ZN5axiom17BucketIdAllocator16NotifyL0CompleteEj(
    axiom::BucketIdAllocator* allocator, uint32_t id) {
    __real__ZN5axiom17BucketIdAllocator16NotifyL0CompleteEj(allocator, id);
    int expected = 3;
    if (!interrupt_phase.compare_exchange_strong(expected, 0)) return;
    const auto runs = allocator->GetCompleteRunsInTier(0);
    const auto found = std::find_if(runs.begin(), runs.end(),
        [id](const auto& run) { return run.id == id; });
    if (found == runs.end() || !found->generation_seq || !found->generation_slot ||
        *found->generation_slot != 0 || found->generation_span != 1) {
        std::cerr << "open-L0 injection did not reach the first slot" << std::endl;
        ::_exit(91);
    }
    size_t slots = 0;
    for (const auto& run : runs)
        if (run.generation_seq == found->generation_seq) slots += run.generation_span;
    if (slots != 1) {
        std::cerr << "open-L0 injection reached an already filled generation" << std::endl;
        ::_exit(91);
    }
    std::cout << "INTERRUPT HIT " << nlohmann::json{{"phase", "l0"}, {"bucket", id},
        {"generation", *found->generation_seq}, {"slot", *found->generation_slot},
        {"span", found->generation_span}, {"complete_slots", slots}}.dump() << std::endl;
    ::_exit(90);
}
#endif

namespace {
using Json=nlohmann::json;
void Check(bool ok,const std::string& why){if(!ok)throw std::runtime_error(why);}
void Ok(const std::error_code& error){if(error)throw std::system_error(error);}
axiom::DatabaseConfig Fixture(const std::string& path,const std::string& pool) {
    // Established small public/column-family correctness fixture mapped onto
    // the fields common to both engines. Never a representative run profile.
    axiom::DatabaseConfig c;c.data_directory=path;c.disable_wal=true;
    c.size_tiered=true;c.rolling_bottom=true;c.optional_compaction_mode=axiom::OptionalCompactionMode::kPaced;
    c.memtable_pipeline_budget_bytes=8u<<20;c.resident_pipeline_budget_bytes=0;
    c.num_memtables=2;c.max_memtable_size=256u<<10;c.adaptive_memtable_shards=false;
    c.memtable_expected_entry_bytes=128;c.max_immutable_memtable_sets=4;
    c.flush_backlog_slowdown_sets=2;c.flush_backlog_stop_sets=4;c.delayed_write_bytes_per_sec=33554432;
    c.l0_max_generations=4;c.l0_full_speed_generations=2;c.k_l0=2;c.k_general=2;
    c.num_flush_threads=2;c.num_flush_sort_threads=0;c.num_compaction_threads=2;c.merge_partitions=2;
    c.align_small_records=true;
    c.page_cache_bytes=65536;c.page_cache_share_pipeline=true;
    c.fold_idle_ms=3000;c.fold_min_runs=2;c.fold_l0_min_runs=1;
    c.trlmap_bit_space_power=12;c.trlmap_lookahead_bits=8;c.trlmap_governor_fill_target=0;c.trlmap_governor_fpr=0.05;c.trlmap_widen_poll_ms=100;
    c.malloc_trim_interval_ms=1000;
#ifdef AXIOM_UPGRADE_READER
    axiom::Options options;options.disable_wal=true;options.memory_budget_bytes=8u<<20;
    options.memtable_shards=2;options.adaptive_memtable_shards=false;options.memtable_bytes=256u<<10;
    options.flush_threads=2;options.compaction_threads=2;options.k_l0=2;options.k_general=2;options.routing_bits=12;
    axiom::DatabaseConfig expected;const auto status=axiom::BuildPublicDatabaseConfig(options,path,&expected);
    Check(status.ok(),status.ToString());
#define SAME(field) Check(c.field==expected.field,"upgrade fixture drift: " #field)
    SAME(disable_wal);SAME(size_tiered);SAME(rolling_bottom);SAME(optional_compaction_mode);
    SAME(memtable_pipeline_budget_bytes);SAME(resident_pipeline_budget_bytes);SAME(num_memtables);
    SAME(max_memtable_size);SAME(adaptive_memtable_shards);SAME(memtable_expected_entry_bytes);
    SAME(max_immutable_memtable_sets);SAME(flush_backlog_slowdown_sets);SAME(flush_backlog_stop_sets);
    SAME(delayed_write_bytes_per_sec);SAME(l0_max_generations);SAME(l0_full_speed_generations);
    SAME(k_l0);SAME(k_general);SAME(num_flush_threads);SAME(num_flush_sort_threads);
    SAME(num_compaction_threads);SAME(merge_partitions);SAME(align_small_records);
    SAME(page_cache_bytes);SAME(page_cache_share_pipeline);SAME(fold_idle_ms);SAME(fold_min_runs);
    SAME(fold_l0_min_runs);SAME(trlmap_bit_space_power);SAME(trlmap_lookahead_bits);
    SAME(trlmap_governor_fill_target);SAME(trlmap_governor_fpr);SAME(trlmap_widen_poll_ms);SAME(malloc_trim_interval_ms);
#undef SAME
#endif
    if(pool!="-")c.storage={axiom::storage::Backend::PrewrittenFile,pool};
    return c;
}
std::array<uint8_t,8> Key(uint64_t number) {
    std::array<uint8_t,8> out{};for(size_t i=0;i<out.size();++i)out[i]=number>>(56-i*8);return out;
}
std::array<uint8_t,24> Value(uint64_t number,bool changed) {
    std::array<uint8_t,24> out{};
    for(size_t i=0;i<out.size();++i)out[i]=uint8_t((number>>(i%8*8))^(i*37)^(changed?0xa5:0x5a));
    return out;
}
uint64_t Fingerprint(const std::array<uint8_t,8>& key,const std::array<uint8_t,24>& value) {
    uint64_t hash=14695981039346656037ull;
    for(auto byte:key){hash^=byte;hash*=1099511628211ull;}
    for(auto byte:value){hash^=byte;hash*=1099511628211ull;}
    return hash;
}
void Write(axiom::Database& db,uint64_t number,bool changed) {
    const auto key=Key(number);const auto value=Value(number,changed);
    Ok(db.Put(key.data(),key.size(),value.data(),value.size()));
}
void Verify(axiom::Database& db,uint64_t count,bool upgraded,const std::filesystem::path& checksums) {
    std::ifstream manifest(checksums,std::ios::binary);Check(bool(manifest),"missing pinned checksum list");
    std::vector<uint8_t> actual;
    const auto total=count+(upgraded?count/1000:0);
    for(uint64_t i=0;i<total;++i) {
        const auto key=Key(i);const auto original=Value(i,false);
        if(i<count){std::array<uint8_t,8> bytes{};manifest.read(reinterpret_cast<char*>(bytes.data()),bytes.size());
            uint64_t recorded=0;for(size_t j=0;j<bytes.size();++j)recorded|=uint64_t(bytes[j])<<(j*8);
            Check(bool(manifest)&&recorded==Fingerprint(key,original),"pinned checksum list differs from reference");}
        const auto expected=Value(i,upgraded&&(i>=count||i%97==0));std::error_code error;
        const bool found=db.Get(key.data(),key.size(),actual,error);Ok(error);
        Check(found&&actual.size()==expected.size()&&std::equal(actual.begin(),actual.end(),expected.begin()),"upgrade key mismatch "+std::to_string(i));
        if((i+1)%std::max<uint64_t>(1,total/10)==0)std::cout<<"VERIFY "<<(i+1)<<'/'<<total<<std::endl;
    }
    Check(manifest.peek()==std::char_traits<char>::eof(),"checksum list has trailing records");
    const auto absent=Key(total);std::error_code error;
    Check(!db.Get(absent.data(),absent.size(),actual,error)&&!error,"unexpected key beyond model");
}
#ifdef AXIOM_UPGRADE_READER
Json Formats(const std::string& directory) {
    Json formats=Json::array();
    for(const auto& entry:axiom::storage::fs::directory_iterator(directory)) {
        if(entry.path().extension()!=".rmeta")continue;
        axiom::BucketMetadata metadata;Ok(metadata.load_from_disk(directory,entry.path().stem().string()));
        formats.push_back({{"file",entry.path().filename().string()},{"record",metadata.record_format},{"page",metadata.page_format}});
    }
    Check(!formats.empty(),"upgrade has no run metadata");return formats;
}
#endif
}
int main(int argc,char** argv) {
    try {
        Check(argc==6,"usage: legacy_upgrade_probe create|verify|upgrade|verify-upgraded|interrupt-before|interrupt-after|interrupt-l0 DIRECTORY POOL_OR_DASH COUNT CHECKSUMS");
        const std::string mode=argv[1],directory=argv[2],pool=argv[3];const auto count=std::stoull(argv[4]);
        Check(count>=1000,"upgrade fixture requires at least 1000 keys");
        const bool interrupt = mode=="interrupt-before" || mode=="interrupt-after" || mode=="interrupt-l0";
        Check(mode=="create"||mode=="verify"||mode=="upgrade"||mode=="verify-upgraded"||mode=="fixture-check"||interrupt,"invalid mode");
        auto config=Fixture(directory,pool);
        if(mode=="fixture-check") {
            Json effective;
#define FIELD(field) effective[#field]=config.field
            FIELD(disable_wal);FIELD(size_tiered);FIELD(rolling_bottom);
            effective["optional_compaction_mode"]=static_cast<int>(config.optional_compaction_mode);
            FIELD(memtable_pipeline_budget_bytes);FIELD(resident_pipeline_budget_bytes);FIELD(num_memtables);
            FIELD(max_memtable_size);FIELD(adaptive_memtable_shards);FIELD(memtable_expected_entry_bytes);
            FIELD(max_immutable_memtable_sets);FIELD(flush_backlog_slowdown_sets);FIELD(flush_backlog_stop_sets);
            FIELD(delayed_write_bytes_per_sec);FIELD(l0_max_generations);FIELD(l0_full_speed_generations);
            FIELD(k_l0);FIELD(k_general);FIELD(num_flush_threads);FIELD(num_flush_sort_threads);
            FIELD(num_compaction_threads);FIELD(merge_partitions);FIELD(align_small_records);
            FIELD(page_cache_bytes);FIELD(page_cache_share_pipeline);FIELD(fold_idle_ms);FIELD(fold_min_runs);
            FIELD(fold_l0_min_runs);FIELD(trlmap_bit_space_power);FIELD(trlmap_lookahead_bits);
            FIELD(trlmap_governor_fill_target);FIELD(trlmap_governor_fpr);FIELD(trlmap_widen_poll_ms);FIELD(malloc_trim_interval_ms);
#undef FIELD
            std::cout<<effective.dump()<<std::endl;return 0;
        }
        if(mode=="create") {
            Check(!std::filesystem::exists(directory)&&!std::filesystem::exists(argv[5]),"producer requires fresh paths");
            if(pool!="-"){Check(!std::filesystem::exists(pool),"pool must be fresh");axiom::storage::CreatePrewrittenFile(pool,256ull<<20);}
        }
        if (interrupt) {
#ifdef AXIOM_UPGRADE_READER
            Check(false, "interrupted legacy fixture requires the pinned producer");
#elif defined(AXIOM_UPGRADE_INTERRUPT_WRAPPER)
            interrupt_phase.store(mode=="interrupt-before" ? 1 : mode=="interrupt-after" ? 2 : 3);
            std::cout << "INTERRUPT ARMED " << mode <<
                (mode=="interrupt-l0" ? " NotifyL0Complete" : " RegisterCompactedRun") << std::endl;
#else
            Check(false, "interrupt modes require the test-only registration wrapper");
#endif
        }
        axiom::Database db(config);
        if (interrupt) {
            // Start from the preserved, fully verified old database. Rewriting
            // identical values makes the logical reference exact even though
            // the old WAL-off producer is killed with unflushed memory.
            // Only an observed call at output registration may satisfy the test.
            // One explicit flush creates exactly one slot of the established
            // K=2 L0 generation; its successor remains unwritten at the crash.
            for (uint64_t i=0; i<(mode=="interrupt-l0" ? 1 : count); ++i) Write(db,i,false);
            db.ForceFlush(); db.Shutdown();
            throw std::runtime_error("pinned compaction interruption was not reached");
        }
        Json report={{"mode",mode},{"keys",count},{"backend",pool=="-"?"directory":"pool"}};
        if(mode=="create") {
            std::ofstream checksums(argv[5],std::ios::binary);Check(bool(checksums),"checksum output open failed");
            for(uint64_t i=0;i<count;++i){Write(db,i,false);const auto hash=Fingerprint(Key(i),Value(i,false));
                std::array<char,8> bytes{};for(size_t j=0;j<bytes.size();++j)bytes[j]=char(hash>>(j*8));checksums.write(bytes.data(),bytes.size());
                if((i+1)%(count/10)==0)std::cout<<"CREATE "<<(i+1)<<'/'<<count<<std::endl;}
            checksums.close();Check(bool(checksums),"checksum output failed");
        } else Verify(db,count,mode=="verify-upgraded",argv[5]);
#ifdef AXIOM_UPGRADE_READER
        if(mode=="upgrade") {
            report["formats_before"]=Formats(directory);
            for(uint64_t i=0;i<count;i+=97)Write(db,i,true);
            for(uint64_t i=count;i<count+count/1000;++i)Write(db,i,true);
            db.ForceFlush();const auto compacted=db.CompactRange();Check(compacted.ok(),compacted.ToString());
            Verify(db,count,true,argv[5]);
        }
#else
        Check(mode!="upgrade"&&mode!="verify-upgraded","pinned producer cannot perform current upgrade");
#endif
        db.Shutdown();report["runs_per_tier"]=db.RunsPerTier();
#ifdef AXIOM_UPGRADE_READER
        report["formats_after"]=Formats(directory);
        if(mode=="upgrade"||mode=="verify-upgraded")for(const auto& format:report["formats_after"])
            Check(format["record"]==2&&format["page"]==2,"compaction did not rewrite every live run to v2");
#endif
        std::cout<<"UPGRADE PASS "<<report.dump()<<std::endl;return 0;
    }catch(const std::exception& error){std::cerr<<"UPGRADE FAILED "<<error.what()<<std::endl;return 1;}
}
