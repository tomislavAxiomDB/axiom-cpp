#define main LegacyOfferedGrowthTestMain
#include "test_offered_driver.cc"
#undef main
namespace {
bool calibrating=false;
class GrowthFake : public Fake {
 public:
  Status Scan(const std::string&t,const std::string&key,int n,const std::vector<std::string>*f,
              std::vector<std::vector<Field>>&out) override {
    if(calibrating){++fixture->scans;return kOK;}
    return Fake::Scan(t,key,n,f,out);
  }
};
DB* CreateGrowth(){return new GrowthFake;}
const bool growth_registered=DBFactory::RegisterDB("growth_fake",CreateGrowth);
utils::Properties GrowthProps(const std::string& path) {
  auto p=Props(path);
  p.SetProperty("dbname","growth_fake");
  p.SetProperty("phase.schedule","M1:100,M1:100,M1:100");
  p.SetProperty("offered.workload_model", "mixgraph-growth-variable");
  p.SetProperty("offered.value_lengths", "long-tail-mean120");
  p.SetProperty("fieldlength", "120");
  return p;
}
uint64_t Word(const std::string& key, size_t start) {
  uint64_t n=0; for (size_t i=start; i<start+8; ++i) n=(n<<8)|static_cast<unsigned char>(key.at(i));
  return n;
}
}
int main(int argc,char**argv) {
  try {
    Check(argc==2 || argc==4,"test_growth_driver DIRECTORY [--calibrate RATE]");
    std::string root=argv[1];
    if (argc==4) {
      Check(std::string(argv[2])=="--calibrate","unknown growth calibration");
      calibrating=true; Fixture fast; fixture=&fast; fast.fast_reads=true;
      auto p=GrowthProps(root+"/calibration.jsonl"); fast.lengths.Init(p);
      p.SetProperty("runthreadcount","96"); p.SetProperty("loadthreadcount","16");
      p.SetProperty("phase.schedule","M1:5000"); p.SetProperty("offered.rates",argv[3]);
      p.SetProperty("offered.arrivals","poisson"); p.SetProperty("phase.sample_ms","1000");
      p.SetProperty("offered.queue_capacity","65536");
      Check(RunOfferedEvaluation(p)==0,"growth calibration failed"); Lifecycle(fast); return 0;
    }
    Fixture invalid; fixture=&invalid;
    for (auto kv : {std::pair{"fieldlength","43"},{"offered.value_lengths","constant"},
                   {"offered.value_lengths","uniform-mean120"},{"offered.missing_get_percent","10"},
                   {"requestdistribution","zipfian"},{"recordcount","999"}}) {
      auto p=GrowthProps(root+"/invalid.jsonl"); p.SetProperty(kv.first,kv.second);
      Check(RunOfferedEvaluation(p)!=0 && invalid.opens==0,"invalid growth config opened database");
    }
    for (int workers:{4,1}) {
      Fixture f; fixture=&f; auto p=GrowthProps(root+"/w"+std::to_string(workers)+".jsonl");
      p.SetProperty("runthreadcount",std::to_string(workers));
      Check(RunOfferedEvaluation(p)==0,"growth driver failed"); Lifecycle(f);
      Check(f.inserts>1000 && f.data.size()==f.inserts && f.updates && f.reads && f.scans,"missing growth operations");
      size_t initial=0;
      for (const auto& row:f.data) {
        auto rank=Word(row.first,0), suffix=Word(row.first,8);
        Check(rank<1000 && row.first==axiom_bench::mixgraph::GrowthKey::Key(998877,rank,suffix),"key identity/bytes");
        initial+=suffix==0;
        Check(row.second.size()==1 && row.second[0].name=="field0", "field shape");
      }
      Check(initial==1000,"initial keyspace lost or collided");
    }
    Fixture held; fixture=&held; held.hold=true;
    auto p=GrowthProps(root+"/held.jsonl");
    p.SetProperty("phase.schedule","M1:40,M1:40"); p.SetProperty("offered.rates","1000,1000");
    p.SetProperty("runthreadcount","1"); p.SetProperty("offered.queue_capacity","4");
    auto run=std::async(std::launch::async,[&]{return RunOfferedEvaluation(p);});
    ReleaseHeld release{held};
    { std::unique_lock<std::mutex> lock(held.hold_mutex);
      Check(held.cv.wait_for(lock,std::chrono::seconds(3),[&]{return held.held.load();}),"no held growth Get"); }
    bool waiting=run.wait_for(std::chrono::milliseconds(130))==std::future_status::timeout;
    bool open=held.closes==0; held.release=true; held.cv.notify_all();
    Check(run.get()==0 && waiting && open,"growth late work not drained"); Lifecycle(held);
    Fixture unheld; fixture=&unheld; p.SetProperty("phase.output",root+"/unheld.jsonl");
    Check(RunOfferedEvaluation(p)==0,"growth replay failed"); Lifecycle(unheld);
    Fixture failed; fixture=&failed; failed.fail_reads=true;
    Check(RunOfferedEvaluation(GrowthProps(root+"/failed.jsonl"))!=0,"growth swallowed native error");
    std::cout<<"PASS growth shared-driver format, lifecycle, replay, overload, drain, native failure\n";
  } catch(const std::exception&e) {std::cerr<<e.what()<<'\n';return 1;}
}
