// Actual trained rank-to-byte functions, exact residuals and verified-positive certificates.
#include "research_learned_membership.h"
#include "research_learned_membership_tests.h"
#include "research_retained_learned_membership.h"
#include "research_retained_learned_membership_tests.h"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <set>
#include <sstream>
#include <unordered_set>
using Clock=std::chrono::steady_clock;
static double seconds(Clock::time_point t){return std::chrono::duration<double>(Clock::now()-t).count();}
static void require(bool b,const char* s){if(!b)throw std::runtime_error(s);}
struct Config {
 size_t entries=8000,mutations=1000,queries=100000,merge_every=250,block_entries=64,max_key_bytes=4096,candidate_radius=2,lookups_per_update=9;
 uint64_t seed=42001; unsigned degree=3;std::string dataset="nonlinear_bytes",method="retained",corpus,output;
};
struct Digest{uint64_t n=14695981039346656037ULL;void number(uint64_t v){for(unsigned i=0;i<8;++i){n^=(v>>(8*i))&255;n*=1099511628211ULL;}}void bytes(std::string_view s){number(s.size());for(unsigned char c:s){n^=c;n*=1099511628211ULL;}}};
struct Mutation{size_t id;bool present;};
struct Trace{
 std::vector<std::string> corpus;std::vector<uint8_t> initial,final,expected;std::vector<Mutation> mutations;std::vector<size_t> probes;
 size_t adds=0,deletes=0,reinserts=0,new_keys=0,raw_bytes=0;Digest digest;
};
static Trace make_trace(const Config& c){
 Trace t;std::mt19937_64 rng(c.seed);const size_t count=c.entries+c.mutations;
 if(c.dataset=="psl"){
  std::ifstream input(c.corpus);require(bool(input),"cannot open corpus");std::string s;
  while(std::getline(input,s)){if(!s.empty()&&s.back()=='\r')s.pop_back();if(s.empty()||s.rfind("//",0)==0)continue;t.corpus.push_back(s);}
  std::sort(t.corpus.begin(),t.corpus.end());require(std::adjacent_find(t.corpus.begin(),t.corpus.end())==t.corpus.end(),"duplicate corpus");
  require(t.corpus.size()>=count,"insufficient corpus");std::shuffle(t.corpus.begin(),t.corpus.end(),rng);t.corpus.resize(count);
 }else{
  const size_t lengths[]={16,64,256,4096};std::vector<std::string> templates;
  for(size_t k=0;k<4;++k){std::string s(lengths[k],0);for(auto& ch:s)ch=static_cast<char>(rng());s[0]=static_cast<char>(k);templates.push_back(std::move(s));}
  std::unordered_set<std::string> seen;
  for(size_t i=0;i<count;++i){const size_t k=i%4;std::string s;
   do {s=templates[k];if(c.dataset=="random_bytes"){for(size_t j=1;j<s.size();++j)s[j]=static_cast<char>(rng());}
    else {const uint64_t x=i/4,v=1000000+7*x*x+13*x;for(unsigned j=0;j<8;++j)s[s.size()-12+j]=static_cast<char>(v>>(56-8*j));}
   }while(!seen.insert(s).second);t.corpus.push_back(std::move(s));
  }
 }
 t.initial.assign(count,0);for(size_t i=0;i<count;++i){require(t.corpus[i].size()<=c.max_key_bytes,"key bound");t.digest.bytes(t.corpus[i]);if(i<c.entries){t.initial[i]=1;t.raw_bytes+=t.corpus[i].size();}}
 t.final=t.initial;std::vector<size_t> live,deleted;for(size_t i=0;i<c.entries;++i)live.push_back(i);size_t next=c.entries;
 for(size_t i=0;i<c.mutations;++i){const bool present=i%2;size_t id;
  if(!present){size_t p=rng()%live.size();id=live[p];live[p]=live.back();live.pop_back();deleted.push_back(id);++t.deletes;}
  else{if(!deleted.empty()&&rng()%4==0){size_t p=rng()%deleted.size();id=deleted[p];deleted[p]=deleted.back();deleted.pop_back();++t.reinserts;}else{id=next++;++t.new_keys;}live.push_back(id);++t.adds;}
  require(bool(t.final[id])!=present,"mutation is not a change");t.final[id]=present;t.mutations.push_back({id,present});t.digest.bytes(t.corpus[id]);t.digest.number(present);
  for(size_t j=0;j<c.lookups_per_update;++j){size_t idq=rng()%count;t.probes.push_back(idq);t.expected.push_back(t.final[idq]);t.digest.bytes(t.corpus[idq]);t.digest.number(t.final[idq]);}
 }
 return t;
}
static std::vector<std::string> materialize(const Trace& t,const std::vector<uint8_t>& state){
 std::vector<std::string> keys;keys.reserve(std::count(state.begin(),state.end(),uint8_t{1}));for(size_t i=0;i<state.size();++i)if(state[i])keys.push_back(t.corpus[i]);std::sort(keys.begin(),keys.end());return keys;
}
static exactkeys::Memory source_memory(const std::vector<std::string>& keys){auto m=exactkeys::VectorMemory(keys);for(const auto& k:keys)m+=exactkeys::learned_membership_detail::StringHeap(k);return m;}
struct Coverage{size_t present=0,accepted=0;double fraction()const{return present?double(accepted)/present:0;}};
static Coverage validate(const Config& c,const Trace& t,exactkeys::RetainedLearnedMembership& r,const std::vector<uint8_t>& state,uint64_t seq,bool rebuilt){
 Coverage v;for(size_t i=0;i<state.size();++i){bool got=r.contains(t.corpus[i],seq);require(!got||state[i],"false positive in exhaustive validation");if(state[i]){++v.present;v.accepted+=got;}}
 if(rebuilt&&c.method!="certificate"&&c.method!="retained")require(v.accepted==v.present,"exact representation missing rebuilt member");
 return v;
}
struct QueryResult{double ns=0;Coverage coverage;exactkeys::LearnedLookupStats stats;};
static QueryResult queries(const Config& c,Trace& t,exactkeys::RetainedLearnedMembership& r,const std::vector<uint8_t>& state,uint64_t seq,bool positive){
 std::vector<size_t> candidates,ids;for(size_t i=0;i<state.size();++i)if(bool(state[i])==positive)candidates.push_back(i);require(!candidates.empty(),"empty query population");
 std::mt19937_64 rng(c.seed+7169+(positive?1:2));std::vector<uint8_t> got(c.queries);ids.reserve(c.queries);
 for(size_t i=0;i<c.queries;++i){size_t id=candidates[rng()%candidates.size()];ids.push_back(id);t.digest.bytes(t.corpus[id]);t.digest.number(positive);}
 r.reset_stats();auto start=Clock::now();for(size_t i=0;i<ids.size();++i)got[i]=r.contains(t.corpus[ids[i]],seq);QueryResult out;out.ns=seconds(start)*1e9/c.queries;out.stats=r.stats();
 for(auto g:got){require(!g||positive,"false positive in timed lookup");out.coverage.accepted+=g;}out.coverage.present=positive?c.queries:0;
 if(positive&&c.method!="certificate"&&c.method!="retained")require(out.coverage.accepted==c.queries,"exact lookup false negative");
 return out;
}
static void stats_json(std::ostream& o,const exactkeys::LearnedLookupStats& s){o<<"{\"queries\":"<<s.queries<<",\"inverse_direct_hits\":"<<s.inverse_direct_hits<<",\"inverse_direct_accepts\":"<<s.inverse_direct_accepts<<",\"search_fallbacks\":"<<s.search_fallbacks<<",\"inverse_candidates\":"<<s.inverse_candidates<<",\"candidate_decodes\":"<<s.candidate_decodes<<",\"fallback_decodes\":"<<s.fallback_decodes<<"}";}
static void lookup_json(std::ostream& o,const QueryResult& q){o<<"{\"ns_per_query\":"<<q.ns<<",\"positive_coverage\":"<<q.coverage.fraction()<<",\"accepted\":"<<q.coverage.accepted<<",\"stats\":";stats_json(o,q.stats);o<<"}";}
static void run(const Config& c){
 auto t=make_trace(c);auto initial=materialize(t,t.initial);auto source=source_memory(initial);auto begin=Clock::now();
 exactkeys::RetainedLearnedMembership r(initial,c.block_entries,c.max_key_bytes,c.degree,(c.method=="certificate"||c.method=="retained"),c.candidate_radius,0,c.method=="plain");const double build_seconds=seconds(begin);
 const auto initial_memory=r.memory();const auto initial_peak=r.construction_peak();const size_t initial_valid=r.valid_entries();const auto initial_cov=validate(c,t,r,t.initial,0,true);
 const auto initial_pos=queries(c,t,r,t.initial,0,true);const auto initial_neg=queries(c,t,r,t.initial,0,false);
 initial.clear();initial.shrink_to_fit();
 std::vector<uint8_t> state=t.initial,observed(t.probes.size());size_t qi=0;double mutation_query_seconds=0,rebuild_seconds=0,materialize_seconds=0;std::vector<double> rebuild_times;size_t peak=r.memory().requested,source_peak=source.requested;size_t model_rebuild_peak=0;double min_precoverage=1;uint64_t seq=0;
 exactkeys::LearnedLookupStats mixed_stats{};auto addstats=[&](const exactkeys::LearnedLookupStats& s){mixed_stats.queries+=s.queries;mixed_stats.inverse_direct_hits+=s.inverse_direct_hits;mixed_stats.inverse_direct_accepts+=s.inverse_direct_accepts;mixed_stats.search_fallbacks+=s.search_fallbacks;mixed_stats.inverse_candidates+=s.inverse_candidates;mixed_stats.candidate_decodes+=s.candidate_decodes;mixed_stats.fallback_decodes+=s.fallback_decodes;};
 auto rebuild=[&](){min_precoverage=std::min(min_precoverage,validate(c,t,r,state,seq,false).fraction());auto start=Clock::now();auto keys=materialize(t,state);const double material=seconds(start);auto input_mem=source_memory(keys);r.rebuild(keys,seq);const double duration=seconds(start);materialize_seconds+=material;rebuild_seconds+=duration;rebuild_times.push_back(duration);source_peak=std::max(source_peak,input_mem.requested);model_rebuild_peak=std::max(model_rebuild_peak,r.last_rebuild_peak().requested);peak=std::max(peak,input_mem.requested+r.last_rebuild_peak().requested);validate(c,t,r,state,seq,true);};
 r.reset_stats();for(size_t i=0;i<t.mutations.size();++i){const auto m=t.mutations[i];seq=i+1;auto start=Clock::now();r.set(t.corpus[m.id],m.present,seq);for(size_t j=0;j<c.lookups_per_update;++j,++qi)observed[qi]=r.contains(t.corpus[t.probes[qi]],seq);mutation_query_seconds+=seconds(start);state[m.id]=m.present;
  if(seq%c.merge_every==0){addstats(r.stats());rebuild();r.reset_stats();}}
 addstats(r.stats());if(seq%c.merge_every)rebuild();Coverage mixed;for(size_t i=0;i<observed.size();++i){require(!observed[i]||t.expected[i],"mixed false positive");if(t.expected[i]){++mixed.present;mixed.accepted+=observed[i];}}
 require(state==t.final,"trace state mismatch");const auto final_cov=validate(c,t,r,state,seq,true);const auto pos=queries(c,t,r,state,seq,true);const auto neg=queries(c,t,r,state,seq,false);
 // Changed-byte and changed-length nonmembers are checked outside measured queries.
 size_t adversarial=0;std::set<std::string> oracle;for(size_t i=0;i<state.size();++i)if(state[i])oracle.insert(t.corpus[i]);
 for(const auto& key:oracle){std::string probe=key;if(probe.empty())probe=std::string(1,'\0');else probe.back()=static_cast<char>(static_cast<unsigned char>(probe.back())^1);if(!oracle.count(probe)){require(!r.current(probe),"adversarial byte false positive");++adversarial;}probe=key;if(!probe.empty())probe.pop_back();else probe=std::string(1,'\xff');if(!oracle.count(probe)){require(!r.current(probe),"adversarial length false positive");++adversarial;}}
 // Fresh replay separates update/retraining cost from the lookup mix.
 exactkeys::RetainedLearnedMembership mutations(materialize(t,t.initial),c.block_entries,c.max_key_bytes,c.degree,(c.method=="certificate"||c.method=="retained"),c.candidate_radius,0,c.method=="plain");auto update_state=t.initial;double update_seconds=0,update_rebuild_seconds=0;
 for(size_t i=0;i<t.mutations.size();++i){auto m=t.mutations[i];auto start=Clock::now();mutations.set(t.corpus[m.id],m.present,i+1);update_seconds+=seconds(start);update_state[m.id]=m.present;if((i+1)%c.merge_every==0||i+1==t.mutations.size()){start=Clock::now();auto keys=materialize(t,update_state);mutations.rebuild(keys,i+1);update_rebuild_seconds+=seconds(start);}}
 validate(c,t,mutations,update_state,seq,true);
 std::ostream* dest=&std::cout;std::ofstream file;if(!c.output.empty()){file.open(c.output);require(bool(file),"cannot open result");dest=&file;}auto& o=*dest;o<<std::setprecision(12);
 o<<"{\n\"status\":\"PASS\",\"config\":{";
 #define FIELD(x) o<<"\"" #x "\":"<<c.x<<",";
 FIELD(entries) FIELD(mutations) FIELD(queries) FIELD(merge_every) FIELD(block_entries) FIELD(max_key_bytes) FIELD(candidate_radius) FIELD(lookups_per_update) FIELD(seed) FIELD(degree)
 #undef FIELD
 o<<"\"dataset\":\""<<c.dataset<<"\",\"method\":\""<<c.method<<"\"},\n\"trace_fnv1a64\":\""<<std::hex<<t.digest.n<<std::dec<<"\",\n";
 o<<"\"correctness\":{\"false_positives\":0,\"correctness_errors\":0,\"adversarial_nonmembers\":"<<adversarial<<"},\n";
 o<<"\"retained_layers\":{\"final_count\":"<<r.layer_count()<<",\"discarded_zero_valid_count\":"<<r.discarded_layers()<<"},\n";
 o<<"\"training\":{\"seconds\":"<<build_seconds<<",\"initial_valid_entries\":"<<initial_valid<<",\"final_valid_entries\":"<<r.valid_entries()<<",\"final_certified_entries\":"<<r.certified_entries()<<",\"initial_positive_coverage\":"<<initial_cov.fraction()<<",\"final_positive_coverage\":"<<final_cov.fraction()<<",\"inverse_fitted_degree\":"<<r.inverse_degree()<<"},\n";
 o<<"\"memory\":{\"initial_requested_bytes\":"<<initial_memory.requested<<",\"initial_usable_bytes\":"<<initial_memory.usable<<",\"initial_bytes_per_entry\":"<<double(initial_memory.requested)/c.entries<<",\"final_requested_bytes\":"<<r.memory().requested<<",\"final_bytes_per_live_entry\":"<<double(r.memory().requested)/final_cov.present<<",\"initial_build_peak_with_source_bytes\":"<<initial_peak.requested+source.requested<<",\"rebuild_peak_with_source_bytes\":"<<peak<<",\"rebuild_peak_bytes_per_live_entry\":"<<double(peak)/final_cov.present<<",\"rebuild_model_peak_bytes\":"<<model_rebuild_peak<<",\"source_materialization_peak_bytes\":"<<source_peak<<",\"initial_raw_key_bytes\":"<<t.raw_bytes<<",\"base_bytes\":"<<r.base_memory().requested<<",\"router_bytes\":"<<r.router_memory().requested<<",\"revocation_bytes\":"<<r.revocation_memory().requested<<",\"parameter_bytes\":"<<r.model_parameter_bytes()<<",\"residual_payload_bytes\":"<<r.residual_payload_bytes()<<",\"raw_payload_bytes\":"<<r.raw_payload_bytes()<<",\"literal_prefix_bytes\":"<<r.literal_prefix_bytes()<<"},\n";
 o<<"\"mixed\":{\"kernel_seconds\":"<<mutation_query_seconds<<",\"rebuild_seconds\":"<<rebuild_seconds<<",\"ops_per_second_including_rebuild\":"<<double(c.mutations+t.probes.size())/(mutation_query_seconds+rebuild_seconds)<<",\"positive_coverage\":"<<mixed.fraction()<<",\"minimum_pre_rebuild_coverage\":"<<min_precoverage<<",\"stats\":";stats_json(o,mixed_stats);o<<"},\n";
 o<<"\"rebuild\":{\"count\":"<<rebuild_times.size()<<",\"total_seconds\":"<<rebuild_seconds<<",\"materialize_seconds\":"<<materialize_seconds<<",\"max_seconds\":"<<*std::max_element(rebuild_times.begin(),rebuild_times.end())<<",\"seconds\":[";for(size_t i=0;i<rebuild_times.size();++i){if(i)o<<",";o<<rebuild_times[i];}o<<"]},\n";
 o<<"\"mutation_only\":{\"kernel_seconds\":"<<update_seconds<<",\"rebuild_seconds\":"<<update_rebuild_seconds<<",\"updates_per_second_with_rebuild\":"<<double(c.mutations)/(update_seconds+update_rebuild_seconds)<<"},\n";
 o<<"\"initial_lookup\":{\"positive\":";lookup_json(o,initial_pos);o<<",\"negative\":";lookup_json(o,initial_neg);o<<"},\n";
 o<<"\"lookup\":{\"positive\":";lookup_json(o,pos);o<<",\"negative\":";lookup_json(o,neg);o<<"},\n";
 o<<"\"trace\":{\"additions\":"<<t.adds<<",\"deletions\":"<<t.deletes<<",\"reinsertions\":"<<t.reinserts<<",\"new_content_insertions\":"<<t.new_keys<<"},\n";
 o<<"\"semantics\":\"Exact positive or UNKNOWN. Retains immutable generators and revoked coordinates; rebuild trains an appended model on current keys not already certified. Inserts and reinsertions are UNKNOWN until recertification, which may fail to certify them. Serial current-generation prototype. All original bytes checked before any model-only coordinate is certified. Rebuild timing and peak include actual sorted full-key source materialization. RSS also includes harness/oracle and two representations during fresh update replay. No native database or disk benchmark.\"\n}\n";
}
int main(int argc,char** argv){try{Config c;bool self=false;for(int i=1;i<argc;++i){std::string a=argv[i];if(a=="--self-test"){self=true;continue;}require(i+1<argc,"missing option value");std::string v=argv[++i];
 #define ARG(s,x) if(a==s){c.x=std::stoull(v);continue;}
 ARG("--entries",entries) ARG("--mutations",mutations) ARG("--queries",queries) ARG("--merge-every",merge_every) ARG("--block-entries",block_entries) ARG("--max-key-bytes",max_key_bytes) ARG("--candidate-radius",candidate_radius) ARG("--lookups-per-update",lookups_per_update) ARG("--seed",seed) ARG("--degree",degree)
 #undef ARG
 if(a=="--dataset")c.dataset=v;else if(a=="--method")c.method=v;else if(a=="--corpus")c.corpus=v;else if(a=="--output")c.output=v;else throw std::invalid_argument("unknown argument: "+a);}
 if(self){RunLearnedSelfTests();RunRetainedLearnedSelfTests();std::cout<<"SELF_TEST_PASS\n";return 0;}
 require(c.entries>=4&&c.mutations>=2&&c.queries&&c.merge_every&&c.block_entries&&c.max_key_bytes==4096,"invalid benchmark configuration");require(c.degree==0||c.degree==1||c.degree==3,"invalid degree");require(c.dataset=="nonlinear_bytes"||c.dataset=="random_bytes"||c.dataset=="psl","invalid dataset");require(c.method=="retained","invalid method");run(c);return 0;
 }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";return 1;}}
