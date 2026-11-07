#include "axiom/db.h"
#include "background_error_fixture.h"
#include "bucket_id_allocator.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <array>
#include <atomic>
#include <cstdarg>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <new>
#include <stdexcept>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static void Insert(TRLMap& map,uint64_t hash,uint16_t value) { map.InsertFromHash(hash,value,false); }
    static IoRetryContext& Owner(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static size_t Levels(DB& db) { return db.NativeForTesting()->trl_map_->LevelCount(); }
    static bool Joined(DB& db) {
        auto& n = *db.NativeForTesting();
        if (!n.shutdown_complete_.load() || n.in_flight_compactions_.load() ||
            n.active_compaction_work_.load() || n.in_flight_flushes_.load()) return false;
        for (const auto& t : n.compaction_threads_) if (t.joinable()) return false;
        for (const auto& t : n.flush_threads_) if (t.joinable()) return false;
        return !n.wal_drain_thread_.joinable() && !n.wal_sync_thread_.joinable() &&
            !n.wal_retire_thread_.joinable() && !n.memtable_prepare_thread_.joinable();
    }
};
struct DatabaseSequenceReadTestPeer {
    struct Image {
        uint32_t maximum;
        std::vector<std::pair<uint32_t,uint32_t>> ranges;
        std::vector<uint32_t> free;
        bool pending;
        bool operator==(const Image& o) const {
            return maximum==o.maximum && ranges==o.ranges && free==o.free && pending==o.pending;
        }
    };
    static Image Save(BucketIdAllocator& allocator) {
        std::lock_guard<std::mutex> lock(allocator.mutex_);
        return {allocator.max_bucket_id_, allocator.tier_ranges_, allocator.free_set_,
                allocator.expansion_pending_};
    }
};
}

namespace {
using namespace axiom;
namespace fs=std::filesystem;
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary); Check(bool(in), "read evidence");
    return {std::istreambuf_iterator<char>(in), {}};
}
void Store(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary|std::ios::trunc);
    out.write(bytes.data(), bytes.size()); out.close(); Check(bool(out), "write fixture bytes");
}
enum class Mode { Open, Write, Partial, Sync, Close, DirectorySync,
                  Read, Truncate, RepairSync, TierSync, TierRename };
struct Fault {
    std::string directory, log, tier;
    Mode mode;
    bool native=false;
    std::atomic<unsigned> hits{0}, short_writes{0};
    std::atomic<bool> held{false}, release{false};
    Fault(const fs::path& path, Mode selected, bool native_case=false)
        : directory(path.string()), log(directory+"/trlmap_layout.log"),
          tier(directory+"/layout.meta.tmp"), mode(selected), native(native_case) {}
    bool Is(int fd, const std::string& path) const noexcept {
        char link[64], name[4096]; std::snprintf(link,sizeof(link),"/proc/self/fd/%d",fd);
        const auto n=::readlink(link,name,sizeof(name));
        return n>=0 && static_cast<size_t>(n)==path.size() && !std::memcmp(name,path.data(),path.size());
    }
};
std::atomic<Fault*> active{nullptr};
thread_local bool in_add=false, after_add=false;
thread_local unsigned refuse_new=0, new_calls=0;
struct Armed {
    explicit Armed(Fault& fault) { Check(active.exchange(&fault)==nullptr,"overlapping fault"); }
    ~Armed() { active.store(nullptr); }
};
Fault* Current() noexcept {
    auto* f=active.load(); return f && (!f->native || in_add || after_add) ? f : nullptr;
}
bool Refuse(Fault& f) noexcept {
    if(f.hits.fetch_add(1)!=0) return false;
    if(f.native) {
        f.held.store(true,std::memory_order_release);
        while(!f.release.load(std::memory_order_acquire)) std::this_thread::yield();
    }
    return true;
}
int Error() noexcept { errno=ENOSPC; return -1; }
TRLMap::LevelConfig Level(uint16_t first) {
    TRLMap::LevelConfig c; c.bitSpacePower=12; c.lookaheadBits=8;
    c.valueBits=1; c.valueMin=first; c.valueMax=first+1; return c;
}
template<class Function> int Failure(Function&& function) {
    try { function(); return 0; }
    catch (const std::system_error& error) { return error.code().value(); }
}
}

extern "C" int __real_open(const char*,int,...);
extern "C" ssize_t __real_write(int,const void*,size_t);
extern "C" ssize_t __real_read(int,void*,size_t);
extern "C" int __real_fsync(int);
extern "C" int __real_close(int);
extern "C" int __real_ftruncate(int,off_t);
extern "C" int __real_rename(const char*,const char*);
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t size) {
    if (refuse_new && ++new_calls==refuse_new) throw std::bad_alloc();
    return __real__Znwm(size);
}
extern "C" bool RealAdd(axiom::TRLMap*,const axiom::TRLMap::LevelConfig&)
    asm("__real__ZN5axiom6TRLMap8AddLevelERKNS0_11LevelConfigE");
extern "C" bool WrapAdd(axiom::TRLMap*,const axiom::TRLMap::LevelConfig&)
    asm("__wrap__ZN5axiom6TRLMap8AddLevelERKNS0_11LevelConfigE");
extern "C" bool WrapAdd(axiom::TRLMap* map,const axiom::TRLMap::LevelConfig& level) {
    const bool prior=in_add; in_add=true;
    struct Reset { bool prior; ~Reset(){in_add=prior;} } reset{prior};
    const bool result=RealAdd(map,level); if(result) after_add=true; return result;
}
extern "C" int __wrap_open(const char* path,int flags,...) {
    mode_t mode=0; if(flags&O_CREAT){va_list args;va_start(args,flags);mode=va_arg(args,int);va_end(args);}
    if(auto* f=Current(); f && f->mode==Mode::Open && (flags&O_APPEND) &&
       f->log==path && Refuse(*f)) return Error();
    return __real_open(path,flags,mode);
}
extern "C" ssize_t __wrap_write(int fd,const void* data,size_t bytes) {
    if(auto* f=Current(); f && f->Is(fd,f->log)) {
        if(f->mode==Mode::Write && Refuse(*f)) return Error();
        if(f->mode==Mode::Partial) {
            if(f->short_writes.fetch_add(1)==0) return __real_write(fd,data,bytes/2);
            if(Refuse(*f)) return Error();
        }
    }
    return __real_write(fd,data,bytes);
}
extern "C" ssize_t __wrap_read(int fd,void* data,size_t bytes) {
    if(auto* f=Current(); f && f->mode==Mode::Read && f->Is(fd,f->log) && Refuse(*f)) return Error();
    return __real_read(fd,data,bytes);
}
extern "C" int __wrap_fsync(int fd) {
    if(auto* f=Current(); f && (((f->mode==Mode::Sync || f->mode==Mode::RepairSync) && f->Is(fd,f->log)) ||
        (f->mode==Mode::DirectorySync && f->Is(fd,f->directory)) ||
        (f->mode==Mode::TierSync && after_add && f->Is(fd,f->tier))) && Refuse(*f)) {
        // Refuse after a real barrier: durable-ahead bytes are deliberately
        // possible. The caller cannot roll them back or report success.
        if(__real_fsync(fd)!=0) return -1;
        return Error();
    }
    return __real_fsync(fd);
}
extern "C" int __wrap_close(int fd) {
    auto* f=Current();
    const bool fail=f && f->mode==Mode::Close && f->Is(fd,f->log) && Refuse(*f);
    const int result=__real_close(fd);
    if(fail) return Error();
    // A cleanup call cannot replace a previously captured write errno.
    if(f && f->hits.load()) errno=EBADF;
    return result;
}
extern "C" int __wrap_ftruncate(int fd,off_t size) {
    if(auto* f=Current(); f && f->mode==Mode::Truncate && f->Is(fd,f->log) && Refuse(*f)) return Error();
    return __real_ftruncate(fd,size);
}
extern "C" int __wrap_rename(const char* from,const char* to) {
    if(auto* f=Current(); f && f->mode==Mode::TierRename && after_add && f->tier==from && Refuse(*f)) return Error();
    return __real_rename(from,to);
}

namespace {
void Direct(const fs::path& path,Mode mode,bool bound,bool abort_policy) {
    fs::create_directories(path);
    IoRetryContext owner, unrelated; owner.SetAbortOnInvariantViolation(abort_policy);
    IoRetryScope ambient(&unrelated);
    std::string before;
    {
        TRLMap map({Level(0)},1,path.string(),false,0.05,0,0,{},bound?&owner:nullptr);
        ShutdownTestPeer::Insert(map,0x1234000000000000ULL,0);
        const auto memory=map.GetMemoryBreakdown(); before=Bytes(path/"trlmap_layout.log");
        Fault fault(path,mode);
        {
            Armed armed(fault);
            Check(Failure([&]{Check(map.AddLevel(Level(2)),"append declined");})==ENOSPC,"append lost exact errno");
            Check(Failure([&]{map.AddLevel(Level(2));})==ENOSPC,"failed append was not sticky");
        }
        Check(fault.hits==1,"fault did not occur exactly once");
        Check(map.LevelCount()==1 && map.GetLevelPackedEntryCount(0)==1 &&
              map.GetByHash(0x1234000000000000ULL)==std::vector<uint16_t>{0},"failed append changed old route authority");
        Check(map.GetMemoryBreakdown().topology_allocation_bytes==memory.topology_allocation_bytes,
              "unpublished successor remained charged");
        Check(owner.error()==(bound?ENOSPC:0) && unrelated.error()==0,"append latched wrong owner");
    }
    IoRetryContext recovered;
    TRLMap map({Level(0)},1,path.string(),false,0.05,0,0,{},&recovered);
    const bool complete=mode==Mode::Sync || mode==Mode::Close || mode==Mode::DirectorySync;
    Check(map.LevelCount()==(complete?2u:1u),"reopen did not use exact complete durable prefix");
    if(!complete) Check(Bytes(path/"trlmap_layout.log")==before,"truncated tail was not removed");
    Check(map.AddLevel(Level(complete?4:2)),"append after reconstruction failed");
    std::cout<<"PASS exact append failure "<<static_cast<int>(mode)<<" bound="<<bound<<" abort="<<abort_policy<<'\n';
}

void Initial(const fs::path& path,Mode mode) {
    fs::create_directories(path);Fault fault(path,mode);IoRetryContext owner;
    {
        Armed armed(fault);
        Check(Failure([&]{TRLMap map({Level(0)},1,path.string(),false,0.05,0,0,{},&owner);})==ENOSPC,
              "initial append failure was ignored");
    }
    Check(fault.hits==1 && owner.error()==ENOSPC,"constructor refusal missing");
    // A zero-byte refusal leaves no record; a reported failed fsync may leave
    // the complete initial record. Both reconstruct the same empty geometry.
    TRLMap recovered({Level(0)},1,path.string(),false,0.05);
    Check(recovered.LevelCount()==1,"initial append recovery changed geometry");
    std::cout<<"PASS initial append refusal and constructor-owned layout cleanup\n";
}

void Tail(const fs::path& path) {
    fs::create_directories(path);
    std::string one,two;
    { TRLMap map({Level(0)},1,path.string(),false,0.05); one=Bytes(path/"trlmap_layout.log");
      Check(map.AddLevel(Level(2)),"prepare second record"); two=Bytes(path/"trlmap_layout.log").substr(one.size()); }
    const auto log=path/"trlmap_layout.log";
    for(size_t tail: {size_t{1},size_t{35},size_t{36},two.size()-1}) {
        Store(log,one+two.substr(0,tail));
        { TRLMap map({Level(0)},1,path.string(),false,0.05);
          Check(map.LevelCount()==1 && Bytes(log)==one,"EOF tail repair lost prefix");
          Check(map.AddLevel(Level(2)),"append behind repaired tail"); }
        { TRLMap map({Level(0)},1,path.string(),false,0.05); Check(map.LevelCount()==2,"new append remains hidden behind tail"); }
    }
    for(Mode mode:{Mode::Read,Mode::Truncate,Mode::RepairSync}) {
        const std::string damaged=one+two.substr(0,1); Store(log,damaged);
        Fault fault(path,mode); IoRetryContext owner;
        { Armed armed(fault);
          Check(Failure([&]{TRLMap map({Level(0)},1,path.string(),false,0.05,0,0,{},&owner);})==ENOSPC,
                "tail read/repair lost exact errno"); }
        Check(fault.hits==1 && owner.error()==ENOSPC,"tail refusal not witnessed");
        if(mode!=Mode::RepairSync) Check(Bytes(log)==damaged,"read/refused truncate modified evidence");
    }
    for(size_t offset:{size_t{0},two.size()-1}) {
        auto damaged=two; damaged[offset]^=0x40; Store(log,one+damaged);
        Check(Failure([&]{TRLMap map({Level(0)},1,path.string(),false,0.05);})==EILSEQ,
              "complete corrupt record was treated as a tail");
        Check(Bytes(log)==one+damaged,"corrupt complete record was truncated");
    }
    std::cout<<"PASS bounded EOF repair, subsequent append, exact read/sync refusal and corruption preservation\n";
}

void Allocator(const fs::path& path) {
    fs::create_directories(path);
    for(unsigned fail:{1u,2u}) {
        BucketIdAllocator allocator(path.string(),1,{{0,1}});
        const auto before=DatabaseSequenceReadTestPeer::Save(allocator);
        std::error_code error; bool threw=false;
        refuse_new=fail; new_calls=0;
        try { auto expansion=allocator.PrepareTierExpansion(1,4,error); }
        catch(const std::bad_alloc&) { threw=true; }
        refuse_new=0;
        Check(threw && new_calls==fail && DatabaseSequenceReadTestPeer::Save(allocator)==before,
              "allocator reserve refusal partially published");
        auto expansion=allocator.PrepareTierExpansion(1,4,error);
        Check(bool(expansion)&&!error,"allocator retry after untouched allocation refusal");
        refuse_new=1;new_calls=0; const auto inserted=expansion.Commit();refuse_new=0;
        Check(inserted==1 && new_calls==0 && allocator.TierRange(1)==std::make_pair(2u,5u),
              "allocator commit allocated or changed range");
    }
    // Only two detached identities remain in this ordinary uint16 namespace.
    // Reserving those exact IDs must exclude a real generation allocation,
    // without holding the allocator mutex while the token is live.
    for(bool quarantine:{false,true}) {
        const auto dir=path/(quarantine?"quarantine":"cancel");fs::create_directories(dir);
        BucketIdAllocator allocator(dir.string(),UINT16_MAX-3u,{{0,0},{1,UINT16_MAX-3u}});
        std::error_code error;
        auto id=allocator.AllocateBucketInTier(1,error);Check(!error&&!id.empty(),"seed allocator run");
        const auto source=allocator.ParseBucketId(id);
        Check(allocator.RegisterCompactedRun(source,1,1,error),"register real source marker");
        {
            auto expansion=allocator.PrepareTierExpansion(2,2,error);Check(bool(expansion)&&!error,"reserve detached boundary");
            Check(allocator.AllocateRunGeneration(1,source,error,true).empty() &&
                  error==std::errc::resource_unavailable_try_again,"detached allocation overlapped reservation");
            if(quarantine) expansion.MayBeDurable();
        }
        id=allocator.AllocateRunGeneration(1,source,error,true);
        Check(quarantine ? id.empty() : !id.empty(),"cancel/quarantine lifetime changed");
        if(!id.empty()) allocator.ReleaseBucket(allocator.ParseBucketId(id));
    }
    std::cout<<"PASS allocator strong preparation, allocation-free commit and detached-range quarantine\n";
}

void Native(const fs::path& path,Mode mode,bool abort_policy) {
    auto options=background_fixture::Options(); options.abort_on_invariant_violation=abort_policy;
    std::unique_ptr<DB> db; Ok(DB::Open(options,path.string(),&db));
    const size_t old_levels=ShutdownTestPeer::Levels(*db);
    Fault fault(path,mode,true); std::map<std::string,std::string> acknowledged;
    struct NativeOwner {
        Fault& fault; std::unique_ptr<DB>& db;
        ~NativeOwner() {
            fault.release.store(true,std::memory_order_release);
            if(db) { db->BeginShutdown(); (void)db->Close(); }
        }
    } native_owner{fault,db};
    {
        Armed armed(fault);
        auto seeding=std::async(std::launch::async,[&] {
            for(unsigned round=0;round!=32 && !fault.hits.load();++round) {
                for(unsigned i=0;i!=80 && !fault.hits.load();++i) {
                    const std::string key="key-"+std::to_string(round*80+i), value(120,'a'+i%20);
                    WriteOptions write;write.sync=true;
                    auto status=db->Put(write,key,value);
                    if(status.ok()) acknowledged.emplace(key,value);
                    else Check(ShutdownTestPeer::Owner(*db).error()==ENOSPC,"unexpected native write error");
                }
                if(fault.hits.load()) break;
                const auto status=db->Flush();
                if(!status.ok()) Check(ShutdownTestPeer::Owner(*db).error()==ENOSPC,"unexpected native flush error");
            }
        });
        struct Drain {
            Fault& fault; DB& db; std::future<void>& seeding;
            ~Drain() {
                fault.release.store(true,std::memory_order_release);
                if(seeding.valid()) { db.BeginShutdown(); seeding.wait(); }
            }
        } drain{fault,*db,seeding};
        background_fixture::Wait([&]{return fault.held.load(std::memory_order_acquire);},
                                "native automatic tier birth not reached");
        // The actual birth owns its publication step but has not returned a
        // refusal yet. A small independent foreground acknowledgement must be
        // recoverable from WAL even after this publication fails.
        WriteOptions durable;durable.sync=true;Ok(db->Put(durable,"wal-only","acknowledged"));
        fault.release.store(true,std::memory_order_release);
        seeding.get();
        acknowledged.emplace("wal-only","acknowledged");
        background_fixture::Wait([&]{return ShutdownTestPeer::Owner(*db).error()==ENOSPC;},"native owner not latched");
    }
    Check(!acknowledged.empty() && fault.hits==1,"native publication refusal missing");
    const bool scalar=mode==Mode::TierSync || mode==Mode::TierRename;
    Check(ShutdownTestPeer::Levels(*db)==old_levels+(scalar?1u:0u),"runtime layout published before append durability");
    const auto log=Bytes(path/"trlmap_layout.log");
    Check(db->Resume().code()==Status::FromError({ENOSPC,std::system_category()}).code(),"Resume cleared publication failure");
    Check(!db->Put({},"refused","x").ok(),"terminal birth admitted write");
    const auto closed=db->Close();
    Check(closed.code()==Status::FromError({ENOSPC,std::system_category()}).code() && ShutdownTestPeer::Joined(*db),
          "native publication close did not preserve error/join");
    Check(Bytes(path/"trlmap_layout.log")==log,"Close rolled back possibly durable layout");
    // This automatic path can have preexisting accepted jobs. Their lawful
    // retirements finish during Close; inspect the joined recovery authority,
    // rather than claiming every transient pathname must survive that drain.
    std::map<std::string,std::string> files;
    bool sst=false,wal=false;
    for(const auto& entry:fs::directory_iterator(path)) {
        const auto name=entry.path().filename().string();
        if(entry.is_regular_file() && (entry.path().extension()==".sst" || entry.path().extension()==".trl" ||
            name.rfind("wal-",0)==0)) {
            auto bytes=Bytes(entry.path());
            sst|=entry.path().extension()==".sst";
            wal|=name.rfind("wal-",0)==0 && bytes.size()>wal_frame::kPage;
            files.emplace(name,std::move(bytes));
        }
    }
    Check(sst && wal,"joined authority lacks SST or acknowledged WAL frame");
    db.reset();
    for(const auto& [name,bytes]:files) Check(Bytes(path/name)==bytes,"destruction changed joined recovery authority");
    Ok(DB::Open(options,path.string(),&db));
    for(const auto& [key,expected]:acknowledged) {
        std::vector<uint8_t> value;Ok(db->Get({},key,&value));
        Check(std::string(value.begin(),value.end())==expected,"native reopen lost acknowledged model");
    }
    std::vector<uint8_t> missing;Check(db->Get({},"refused",&missing).IsNotFound(),"refused write survived");
    Ok(db->Close());
    std::cout<<"PASS actual automatic rolling publication refusal and full acknowledged reopen model\n";
}
}

int main() {
    ::alarm(160);
    char temporary[]="/tmp/axiom-layout-publication-XXXXXX";
    const char* made=::mkdtemp(temporary);if(!made)return 2;const fs::path root=made;
    try {
        unsigned n=0;
        for(auto mode:{Mode::Open,Mode::Write,Mode::Partial,Mode::Sync,Mode::Close,Mode::DirectorySync})
            Direct(root/std::to_string(n++),mode,true,false);
        Direct(root/"unbound",Mode::Partial,false,false);
        Direct(root/"abort-optin",Mode::Sync,true,true);
        Initial(root/"initial-write",Mode::Write);Initial(root/"initial-sync",Mode::Sync);
        Tail(root/"tails");Allocator(root/"allocator");
        Native(root/"native-append",Mode::Write,false);
        Native(root/"native-scalar",Mode::TierSync,true);
        fs::remove_all(root);
        std::cout<<"PASS layout publication ordering, exact errors, repaired tail and reserved identity recovery\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<"FAIL "<<error.what()<<" evidence="<<root<<'\n';return 1;}
}
