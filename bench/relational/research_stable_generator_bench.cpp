// Standalone serial learned-certificate cost study; not the native FK engine.
#define main retained_membership_reference_main
#include "research_retained_learned_membership.cpp"
#undef main
#include "research_stable_generator_membership.h"
#include "research_stable_generator_tests.h"
#include "research_cold_key_store.h"
#include "research_cold_key_store_tests.h"
#include <deque>
#include <filesystem>
#include <numeric>
using Store=exactkeys::research::DiskKeyStore;
using IO=Store::Counters;
static IO minus_io(IO a,IO b){return {a.read_ops-b.read_ops,a.read_bytes-b.read_bytes,a.write_ops-b.write_ops,a.write_bytes-b.write_bytes,a.sync_ops-b.sync_ops};}
static void add_io(IO& a,IO b){a.read_ops+=b.read_ops;a.read_bytes+=b.read_bytes;a.write_ops+=b.write_ops;a.write_bytes+=b.write_bytes;a.sync_ops+=b.sync_ops;}
static void io_json(std::ostream& o,IO x){o<<"{\"read_ops\":"<<x.read_ops<<",\"read_bytes\":"<<x.read_bytes<<",\"write_ops\":"<<x.write_ops<<",\"write_bytes\":"<<x.write_bytes<<",\"sync_ops\":"<<x.sync_ops<<"}";}
struct ActiveIds {
 std::vector<size_t> ids,pos;
 explicit ActiveIds(size_t n):pos(n,SIZE_MAX){}
 void add(size_t id){require(pos[id]==SIZE_MAX,"duplicate live id");pos[id]=ids.size();ids.push_back(id);}
 void erase(size_t id){if(pos[id]==SIZE_MAX)return;size_t p=pos[id];ids[p]=ids.back();pos[ids[p]]=p;ids.pop_back();pos[id]=SIZE_MAX;}
 bool has(size_t id)const{return pos[id]!=SIZE_MAX;}
 size_t choose(std::mt19937_64& rng)const{require(!ids.empty(),"empty query population");return ids[std::uniform_int_distribution<size_t>(0,ids.size()-1)(rng)];}
};
struct Workload {Trace trace;std::vector<size_t> queries;Digest digest;};
static Workload workload(const Config& c,const std::string& profile){
 Workload w;w.trace=make_trace(c);ActiveIds live(w.trace.corpus.size()),hot(w.trace.corpus.size());
 for(size_t i=0;i<c.entries;++i)live.add(i);
 std::vector<size_t> last(w.trace.corpus.size());std::deque<std::pair<size_t,size_t>> recent;
 std::mt19937_64 rng(c.seed^(profile=="uniform_live"?0x554e49464f524dULL:0x484f545155455259ULL));
 for(size_t i=0;i<c.mutations;++i){const auto m=w.trace.mutations[i];const size_t seq=i+1;
  if(m.present){live.add(m.id);hot.add(m.id);last[m.id]=seq;recent.emplace_back(seq,m.id);}else{live.erase(m.id);hot.erase(m.id);}
  while(!recent.empty()&&seq-recent.front().first>=c.merge_every){auto p=recent.front();recent.pop_front();if(last[p.second]==p.first)hot.erase(p.second);}
  for(size_t j=0;j<c.lookups_per_update;++j){bool usehot=profile=="recent_hot"&&std::uniform_int_distribution<unsigned>(0,99)(rng)<80&&!hot.ids.empty();size_t id=(usehot?hot:live).choose(rng);w.queries.push_back(id);w.digest.number(seq);w.digest.bytes(w.trace.corpus[id]);}
 }
 return w;
}
struct Arm {
 std::string method,path;double setup_seconds=0,training_seconds=0,kernel_seconds=0,query_seconds=0,mutation_seconds=0,cleanup_seconds=0;
 IO setup_io{},training_io{},query_io{},mutation_io{},total_io{};
 size_t queries=0,certified_queries=0,initial_certified=0,final_certified=0,admitted=0,rejected=0,model_count=0;
 size_t initial_model_bytes=0,final_model_bytes=0,model_peak=0,build_peak=0,source_bytes=0,router_bytes=0,occupancy_bytes=0,parameters=0,literals=0;
 size_t initial_model_usable=0,model_peak_usable=0,lifetime_model_peak=0,scan_peak_upper_bound=0,overall_peak_upper_bound=0;
 size_t last_window_queries=0,last_window_certified=0;uint64_t disk_bytes=0;
};
static Arm arm(const Config& c,const Workload& w,const std::string& profile,const std::string& method,const std::string& scratch,size_t budget){
 Arm a;a.method=method;a.path=scratch+"/"+c.dataset+"-"+std::to_string(c.mutations)+"-"+std::to_string(c.seed)+"-"+profile+"-"+method+".dat";
 Store db(a.path);auto initial=materialize(w.trace,w.trace.initial);auto start=Clock::now();db.Load(initial);a.setup_seconds=seconds(start);a.setup_io=db.counters();db.ResetCounters();initial.clear();initial.shrink_to_fit();
 std::unique_ptr<exactkeys::StableGeneratorMembership> model;
 if(method=="stable"){
  start=Clock::now();auto keys=db.ScanPresent();a.source_bytes=source_memory(keys).requested;
  model=std::make_unique<exactkeys::StableGeneratorMembership>(keys,c.block_entries,c.max_key_bytes,c.degree,c.candidate_radius,budget,0);
  keys.clear();keys.shrink_to_fit();a.training_seconds=seconds(start);a.training_io=db.counters();a.initial_model_bytes=model->memory().requested;a.model_peak=a.initial_model_bytes;a.initial_model_usable=model->memory().usable;a.model_peak_usable=a.initial_model_usable;
  a.build_peak=model->construction_peak().requested+a.source_bytes;
  a.scan_peak_upper_bound=a.source_bytes+c.entries*(sizeof(size_t)+2*sizeof(std::string))+2*sizeof(std::vector<size_t>);a.initial_certified=model->certified_entries();db.ResetCounters();
 }
 size_t qi=0;auto kernel=Clock::now();
 for(size_t i=0;i<c.mutations;++i){auto m=w.trace.mutations[i];uint64_t seq=i+1;auto before=db.counters();start=Clock::now();
  db.Set(w.trace.corpus[m.id],m.present,seq);if(model)model->set(w.trace.corpus[m.id],m.present,seq);
  a.mutation_seconds+=seconds(start);add_io(a.mutation_io,minus_io(db.counters(),before));before=db.counters();start=Clock::now();
  for(size_t j=0;j<c.lookups_per_update;++j,++qi){const auto& key=w.trace.corpus[w.queries[qi]];bool certified=model&&model->contains(key,seq);a.certified_queries+=certified;++a.queries;
   if(!certified)require(db.Get(key),"cold FK lookup failed current parent");
   if(seq>c.mutations-c.merge_every){++a.last_window_queries;a.last_window_certified+=certified;}}
  a.query_seconds+=seconds(start);add_io(a.query_io,minus_io(db.counters(),before));
  if(model){const auto mem=model->memory();a.model_peak=std::max(a.model_peak,mem.requested);a.model_peak_usable=std::max(a.model_peak_usable,mem.usable);require(mem.requested<=budget&&mem.usable<=budget,"resident model budget exceeded");}
 }
 a.kernel_seconds=seconds(kernel);a.total_io=a.training_io;add_io(a.total_io,db.counters());
 // Independent post-measurement full-byte/state validation, not a timed workload.
 for(size_t id=0;id<w.trace.corpus.size();++id){const auto& key=w.trace.corpus[id];bool got=model&&model->contains(key,c.mutations);require(!got||w.trace.final[id],"stable certificate false positive");if(got)++a.final_certified;require(db.Get(key)==bool(w.trace.final[id]),"persisted final membership mismatch");}
 if(model){require(a.final_certified==model->certified_entries(),"stable count mismatch");a.final_model_bytes=model->memory().requested;a.occupancy_bytes=model->occupancy_bytes();a.parameters=model->parameter_bytes();a.literals=model->literal_bytes();a.model_count=model->model_count();a.admitted=model->admitted_insertions();a.rejected=model->rejected_insertions();}
 if(model){a.lifetime_model_peak=model->construction_peak().requested;a.overall_peak_upper_bound=std::max({a.build_peak,a.scan_peak_upper_bound,a.lifetime_model_peak});}
 a.router_bytes=db.router_memory_requested();a.disk_bytes=db.file_bytes();start=Clock::now();db.RemoveOwnedFile();a.cleanup_seconds=seconds(start);return a;
}
static void arm_json(std::ostream& o,const Arm& a,size_t entries){
 o<<"{\"method\":\""<<a.method<<"\",\"queries\":"<<a.queries<<",\"certified_queries\":"<<a.certified_queries<<",\"query_coverage\":"<<double(a.certified_queries)/a.queries<<",\"initial_certified\":"<<a.initial_certified<<",\"final_certified\":"<<a.final_certified<<",\"final_coverage\":"<<double(a.final_certified)/entries<<",\"last_window_coverage\":"<<double(a.last_window_certified)/a.last_window_queries<<",\"admitted_insertions\":"<<a.admitted<<",\"rejected_insertions\":"<<a.rejected<<",\"models\":"<<a.model_count<<",";
 o<<"\"seconds\":{\"shared_setup\":"<<a.setup_seconds<<",\"training\":"<<a.training_seconds<<",\"query\":"<<a.query_seconds<<",\"mutation\":"<<a.mutation_seconds<<",\"kernel\":"<<a.kernel_seconds<<",\"training_plus_kernel\":"<<a.training_seconds+a.kernel_seconds<<",\"cleanup\":"<<a.cleanup_seconds<<"},";
 o<<"\"memory\":{\"initial_model_usable_bytes\":"<<a.initial_model_usable<<",\"peak_model_usable_bytes\":"<<a.model_peak_usable<<",\"lifetime_model_transient_peak_bytes\":"<<a.lifetime_model_peak<<",\"source_scan_peak_upper_bound_bytes\":"<<a.scan_peak_upper_bound<<",\"overall_accelerator_peak_upper_bound_bytes\":"<<a.overall_peak_upper_bound<<",\"initial_model_bytes\":"<<a.initial_model_bytes<<",\"final_model_bytes\":"<<a.final_model_bytes<<",\"peak_model_bytes\":"<<a.model_peak<<",\"peak_model_bytes_per_entry\":"<<double(a.model_peak)/entries<<",\"build_peak_with_source_bytes\":"<<a.build_peak<<",\"source_materialization_bytes\":"<<a.source_bytes<<",\"shared_router_bytes\":"<<a.router_bytes<<",\"occupancy_bytes\":"<<a.occupancy_bytes<<",\"parameter_bytes\":"<<a.parameters<<",\"literal_bytes\":"<<a.literals<<"},\"io\":{\"training\":";io_json(o,a.training_io);o<<",\"query\":";io_json(o,a.query_io);o<<",\"mutation\":";io_json(o,a.mutation_io);o<<",\"training_plus_kernel\":";io_json(o,a.total_io);o<<",\"shared_setup\":";io_json(o,a.setup_io);o<<"},\"disk_bytes\":"<<a.disk_bytes<<",\"owned_scratch_removed\":true}";
}
int main(int argc,char** argv){try{
 Config c;std::string scratch,profile="uniform_live";size_t budget=0;bool self=false;
 for(int i=1;i<argc;++i){std::string k=argv[i];if(k=="--self-test"){self=true;continue;}require(i+1<argc,"missing option");std::string v=argv[++i];
 #define BENCH_ARG(s,x) if(k==s){c.x=std::stoull(v);continue;}
 BENCH_ARG("--entries",entries) BENCH_ARG("--mutations",mutations) BENCH_ARG("--queries",queries) BENCH_ARG("--merge-every",merge_every) BENCH_ARG("--block-entries",block_entries) BENCH_ARG("--max-key-bytes",max_key_bytes) BENCH_ARG("--candidate-radius",candidate_radius) BENCH_ARG("--lookups-per-update",lookups_per_update) BENCH_ARG("--degree",degree) BENCH_ARG("--seed",seed)
 #undef BENCH_ARG
 if(k=="--scratch-root")scratch=v;else if(k=="--profile")profile=v;else if(k=="--dataset")c.dataset=v;else if(k=="--corpus")c.corpus=v;else if(k=="--output")c.output=v;else if(k=="--owned-byte-budget")budget=std::stoull(v);else throw std::invalid_argument("unknown option: "+k);
 }
 require(!scratch.empty()&&std::filesystem::is_directory(scratch),"explicit existing scratch directory required");
 if(self){RunStableGeneratorTests();exactkeys::research::RunColdKeyStoreTests(scratch+"/store-selftest");std::cout<<"SELF_TEST_PASS\n";return 0;}
 require(c.entries>=4&&c.mutations%2==0&&c.mutations>=c.merge_every&&c.merge_every&&c.block_entries&&c.max_key_bytes==4096&&c.degree==3&&c.candidate_radius==2&&c.lookups_per_update==9,"invalid benchmark fixture");require(profile=="uniform_live"||profile=="recent_hot","invalid query profile");require(budget>0,"explicit model budget required");
 auto w=workload(c,profile);Arm direct,stable;bool stable_first=c.seed%2==0;
 if(stable_first){stable=arm(c,w,profile,"stable",scratch,budget);direct=arm(c,w,profile,"direct",scratch,budget);}else{direct=arm(c,w,profile,"direct",scratch,budget);stable=arm(c,w,profile,"stable",scratch,budget);}
 require(direct.mutation_io.read_ops==stable.mutation_io.read_ops&&direct.mutation_io.read_bytes==stable.mutation_io.read_bytes&&direct.mutation_io.write_ops==stable.mutation_io.write_ops&&direct.mutation_io.write_bytes==stable.mutation_io.write_bytes&&direct.mutation_io.sync_ops==stable.mutation_io.sync_ops,"shared mutation work drift");
 std::ofstream file(c.output);require(bool(file),"output path required");auto& o=file;o<<std::setprecision(12)<<"{\"status\":\"PASS\",\"config\":{";
 #define CONFIG_FIELD(x) o<<"\"" #x "\":"<<c.x<<",";
 CONFIG_FIELD(entries) CONFIG_FIELD(mutations) CONFIG_FIELD(merge_every) CONFIG_FIELD(block_entries) CONFIG_FIELD(max_key_bytes) CONFIG_FIELD(candidate_radius) CONFIG_FIELD(lookups_per_update) CONFIG_FIELD(seed) CONFIG_FIELD(degree)
 #undef CONFIG_FIELD
 o<<"\"dataset\":\""<<c.dataset<<"\",\"profile\":\""<<profile<<"\",\"owned_byte_budget\":"<<budget<<"},\"stable_first\":"<<(stable_first?"true":"false")<<",\"source_trace_fnv1a64\":\""<<std::hex<<w.trace.digest.n<<"\",\"query_trace_fnv1a64\":\""<<w.digest.n<<std::dec<<"\",\"correctness\":{\"false_positives\":0,\"final_disk_validation\":\"PASS\",\"shared_mutation_io_identical\":true},\"direct\":";arm_json(o,direct,c.entries);o<<",\"stable\":";arm_json(o,stable,c.entries);
 o<<",\"comparison\":{\"training_plus_kernel_time_ratio\":"<<(stable.training_seconds+stable.kernel_seconds)/direct.kernel_seconds<<",\"training_plus_kernel_read_bytes_ratio\":"<<double(stable.total_io.read_bytes)/direct.total_io.read_bytes<<",\"query_time_ratio\":"<<stable.query_seconds/direct.query_seconds<<"},\"scope\":\"Actual serial O_DIRECT scratch-file reads plus identical synchronous parent state writes. Hash routing and exact disk-key verification are shared; no fixture ID routes. Initial source scan and model fitting charged. Existing file creation is shared preparation and reported separately. OS cache bypass, not guaranteed NAND-cold. Not native Axiom/FK concurrency/recovery or representative engine throughput.\"}\n";
 return 0;
 }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";return 1;}}
