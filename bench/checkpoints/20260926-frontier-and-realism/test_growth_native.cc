#include "core/db_factory.h"
#include "core/growth_key_model.h"
#include "core/mixgraph_model.h"
#include <array>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
using namespace ycsbc;
namespace {
constexpr uint64_t kSeed=2026092601;
using Coord=std::pair<uint64_t,uint64_t>;
std::map<std::string,Coord> expected;
void Check(bool ok,const char*why){if(!ok)throw std::runtime_error(why);}
std::string Key(Coord n){return axiom_bench::mixgraph::GrowthKey::Key(kSeed,n.first,n.second);}
std::vector<DB::Field> Value(Coord n,unsigned generation){
  constexpr std::array<unsigned,6> lengths{40,72,136,264,520,1032};
  auto length=lengths[(n.first+n.second+generation)%lengths.size()];
  std::string bytes(length,'\0');
  uint64_t word=axiom_bench::mixgraph::GrowthKey::Mix(n.first ^
      axiom_bench::mixgraph::GrowthKey::Mix(n.second) ^ (uint64_t(generation)<<32));
  for(size_t i=0;i<bytes.size();++i){
    if(!(i&7))word=axiom_bench::mixgraph::GrowthKey::Mix(word+0x9e3779b97f4a7c15ULL);
    bytes[i]=char(word>>(8*(i&7)));
  }
  return {{"field0",std::move(bytes)}};
}
void Equal(const std::vector<DB::Field>&a,const std::vector<DB::Field>&b){
  Check(a.size()==1 && a[0].name==b[0].name && a[0].value==b[0].value,"growth content/order/length mismatch");
}
void Verify(DB&db,unsigned generation){
  for(const auto&item:expected){std::vector<DB::Field>out;
    Check(db.Read("usertable",item.first,nullptr,out)==DB::kOK,"growth Get failed");
    Equal(out,Value(item.second,generation));}
  for(Coord start:{Coord{0,0},{17,0},{17,1},{997,0},{997,999999},{4095,0},{4096,0}})
    for(unsigned length:{1u,3u,100u,9999u}){
      std::vector<std::vector<DB::Field>>rows;
      Check(db.Scan("usertable",Key(start),length,nullptr,rows)==DB::kOK,"growth Scan failed");
      auto it=expected.lower_bound(Key(start)); size_t n=0;
      for(;n<length && it!=expected.end();++it,++n){
        Check(n<rows.size(),"growth Scan truncated");Equal(rows[n],Value(it->second,generation));}
      Check(n==rows.size(),"growth Scan extra rows");
    }
}
}
int main(int argc,char**argv){
  try{
    Check(argc==3,"test_growth_native ENGINE PROPERTIES");utils::Properties p;
    std::ifstream input(argv[2]);Check(bool(input),"missing properties");p.Load(input);
    p.SetProperty("dbname",argv[1]);NoneMeasurements m;
    auto create=[&]{std::unique_ptr<DB>db(DBFactory::CreateDB(&p,&m));
      Check(bool(db),"native adapter missing");db->ValidateConfiguration();db->Init();return db;};
    auto db=create();axiom_bench::mixgraph::PrefixModel order(4096);
    for(unsigned ordinal=0;ordinal<4096;++ordinal){Coord n{order.LoadRank(ordinal,kSeed),0};auto v=Value(n,0);
      Check(db->Insert("usertable",Key(n),v)==DB::kOK,"initial growth Insert failed");
      Check(expected.emplace(Key(n),n).second,"initial key collision");}
    db->PrepareForRun();Verify(*db,0);
    for(unsigned id=0;id<1024;++id){Coord n{(id*37)%4096,uint64_t(id)+1};auto v=Value(n,0);
      Check(db->Insert("usertable",Key(n),v)==DB::kOK,"new growth Insert failed");
      Check(expected.emplace(Key(n),n).second,"new insert collision");}
    Verify(*db,0);
    for(unsigned generation=1;generation<=6;++generation){
      for(const auto&item:expected){auto v=Value(item.second,generation);
        Check(db->Update("usertable",item.first,v)==DB::kOK,"growth Update failed");}
      Verify(*db,generation);db->Cleanup();db.reset();
      p.SetProperty("splinterdb.open_existing","true");p.SetProperty("doload","false");
      db=create();Verify(*db,generation);
    }
    db->Cleanup();std::cout<<"PASS growth native variable16..256-byte keys,40..1032-byte fields, interleaved inserts/scans, grow/shrink and six clean reopens\n";
  }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
}
