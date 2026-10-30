// General byte-key membership experiment; no Axiom engine or supplied key domain.
#include "research_arbitrary_membership.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

using Clock=std::chrono::steady_clock;
static double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}
static void check(bool good,const char* reason) {
    if (!good) throw std::runtime_error(reason);
}
struct Config {
    size_t entries=20000, mutations=4000, queries=200000, merge_every=1000;
    size_t restart_every=32, max_key_bytes=4096, lookups_per_update=9;
    uint64_t seed=42001;
    std::string dataset="random_mixed", method="compressed", output;
};
static exactkeys::Encoding encoding(const Config& c) {
    if (c.method=="plain") return exactkeys::Encoding::Plain;
    return c.dataset=="uint64_sparse" ? exactkeys::Encoding::Uint64Delta :
                                       exactkeys::Encoding::FrontCoded;
}
static std::string numeric_key(uint64_t n) {
    std::string key(8,'\0');
    for (unsigned i=0;i<8;++i) key[i]=static_cast<char>(n>>(56-i*8));
    return key;
}
static std::vector<std::string> sorted(std::vector<std::string> values) {
    std::sort(values.begin(),values.end());
    values.erase(std::unique(values.begin(),values.end()),values.end()); return values;
}
static void self_test() {
    using exactkeys::Encoding;
    for (auto codec : {Encoding::FrontCoded,Encoding::Plain}) {
        const auto tiny=sorted({"",std::string(1,'\0'),std::string(1,'\xff')});
        exactkeys::Base narrow(tiny,1,1,codec);
        for (const auto& key:tiny) check(narrow.contains(key),"one-byte/restart-one boundary");
        check(!narrow.contains("aa"),"narrow oversize accepted");
        exactkeys::Base empty({},1,1,codec);
        check(!empty.contains(""),"empty dictionary false positive");
        exactkeys::Certificate bounded({"a"},1,4096,2,codec);
        bounded.set("b",true,1);bounded.set("c",true,2);
        bool rejected=false;try { bounded.set("d",true,3); } catch(const std::exception&) { rejected=true; }
        check(rejected && bounded.live_count()==3 && !bounded.current("d"),"capacity rejection not atomic");
        bounded.merge(2);bounded.set("d",true,3);
        check(bounded.current("d") && bounded.live_count()==4,"capacity not restored by merge");
    }
    for (auto codec : {Encoding::FrontCoded,Encoding::Plain,Encoding::Uint64Delta}) {
        const bool integer=codec==Encoding::Uint64Delta;
        std::vector<std::string> keys;
        if (integer) {
            for (uint64_t n : {0ULL,1ULL,127ULL,128ULL,65535ULL,65536ULL,
                              0x7fffffffffffffffULL,0x8000000000000000ULL,~0ULL})
                keys.push_back(numeric_key(n));
        } else {
            keys={"",std::string(1,'\0'),std::string(2,'\0'),std::string("\0\xff",2),
                  "a","aa",std::string("aa\0",3),"b",std::string(4096,'x')};
            auto near=keys.back(); near.back()='y'; keys.push_back(near);
        }
        keys=sorted(keys);
        exactkeys::Base base(keys,4,4096,codec);
        auto cursor=base.cursor(); std::string_view key; size_t index=0;
        while (cursor.next(key)) { check(index<keys.size() && key==keys[index++],"base iteration"); }
        check(index==keys.size(),"base iteration size");
        for (const auto& k:keys) check(base.contains(k),"base missing key");
        check(!base.contains(integer ? numeric_key(54321) : std::string("unknown")),"base false positive");
        check(!base.contains(std::string(4097,'x')),"oversize lookup accepted");
        exactkeys::Certificate cert(keys,4,4096,16,codec);
        const std::string old=keys[2], fresh=integer ? numeric_key(987654321) : std::string("fresh\0key",9);
        cert.set(old,false,1); cert.set(fresh,true,2); cert.freeze();
        cert.set(old,true,3); cert.set(fresh,false,4);
        check(cert.current(old) && !cert.current(fresh),"active frozen precedence");
        check(!cert.contains(old,1) && !cert.contains(fresh,1),"snapshot false positive");
        cert.merge(2);
        check(cert.current(old) && !cert.current(fresh),"merge lost active delta");
        check(!cert.contains(keys[0],1),"old source snapshot accepted");
        cert.merge(4);
        for (const auto& k:keys) check(cert.current(k),"merge current mismatch");
        check(cert.live_count()==keys.size(),"merge live count");
        const auto before=cert.memory();
        bool rejected=false;
        try { cert.set(std::string(4097,'x'),true,5); } catch (const std::exception&) { rejected=true; }
        check(rejected && cert.live_count()==keys.size(),"oversize mutation not atomic");
        check(before.requested<=cert.memory().requested,"unexpected ownership shrink");
        if (integer) {
            rejected=false;
            try { cert.set(std::string(7,'x'),true,5); } catch(const std::exception&) { rejected=true; }
            check(rejected && cert.live_count()==keys.size() && !cert.current(std::string(7,'x')),
                  "wrong integer width mutation not atomic");
        }
        // Same hash bucket, exact byte equality and snapshot validation against
        // full historical sets; false means UNKNOWN for overwritten histories.
        std::vector<std::string> universe;
        for (uint64_t i=0;i<50;++i) universe.push_back(integer ? numeric_key(i*982451653ULL) :
            std::string("prefix\0",7)+std::string(1,static_cast<char>(i))+std::string(i%13,'\xff'));
        auto initial=sorted(std::vector<std::string>(universe.begin(),universe.begin()+25));
        exactkeys::Certificate random(initial,64,4096,64,codec);
        std::set<std::string> state(initial.begin(),initial.end());
        std::vector<std::set<std::string>> history{state};
        std::mt19937_64 rng(9301);
        for (uint64_t seq=1;seq<=250;++seq) {
            const auto& k=universe[rng()%universe.size()]; const bool present=rng()%2;
            random.set(k,present,seq);
            if (present) state.insert(k); else state.erase(k);
            history.push_back(state);
            if (seq%11==0) random.freeze();
            if (seq%11==2 && random.frozen()) random.merge(seq-2);
            for (const auto& q:universe) {
                check(random.current(q)==bool(state.count(q)),"random current mismatch");
                for (uint64_t snap : {uint64_t{0},seq/2,seq})
                    check(!random.contains(q,snap) || history[snap].count(q),"random snapshot false positive");
            }
            check(random.live_count()==state.size(),"random live count");
        }
        if (random.frozen()) random.merge(250);
        else random.merge(250);
        for (const auto& q:universe) check(random.current(q)==bool(state.count(q)),"random final merge");
    }
}
struct Digest {
    uint64_t value=14695981039346656037ULL;
    void number(uint64_t n) { for (unsigned i=0;i<8;++i) { value^=(n>>(8*i))&255; value*=1099511628211ULL; } }
    void bytes(std::string_view s) { number(s.size()); for (unsigned char ch:s) { value^=ch; value*=1099511628211ULL; } }
};
struct Mutation { size_t id; bool present; };
struct Trace {
    std::vector<std::string> corpus, initial_keys;
    std::vector<uint8_t> initial, final, expected;
    std::vector<Mutation> mutations;
    std::vector<size_t> queries;
    size_t adds=0,deletes=0,reinserts=0,new_keys=0;
    uint64_t initial_raw_bytes=0,final_raw_bytes=0;
    Digest digest;
};
static Trace make_trace(const Config& c) {
    Trace t; std::mt19937_64 rng(c.seed);
    std::unordered_set<std::string> unique;
    std::vector<std::string> prefixes;
    for (size_t group=0;group<16;++group) {
        const size_t n=std::min(c.max_key_bytes-64,size_t{32}<<(group%7));
        std::string p(n,'\0'); for (auto& ch:p) ch=static_cast<char>(rng());
        prefixes.push_back(std::move(p));
    }
    for (size_t i=0;i<c.entries+c.mutations;++i) {
        std::string key;
        do {
            if (c.dataset=="uint64_sparse") key=numeric_key(i==0 ? 0 : (i==1 ? UINT64_MAX : rng()));
            else if (c.dataset=="shared_prefix") {
                key=prefixes[i%prefixes.size()];
                const size_t suffix=8+rng()%48;
                for (size_t j=0;j<suffix;++j) key.push_back(static_cast<char>(rng()));
            } else {
                const size_t lengths[]={16,64,256,4096};
                const size_t length=c.dataset=="random_4096" ? c.max_key_bytes : lengths[i%4];
                key.assign(length,'\0'); for (auto& ch:key) ch=static_cast<char>(rng());
            }
        } while (!unique.insert(key).second);
        t.digest.bytes(key); t.corpus.push_back(std::move(key));
    }
    t.initial.assign(t.corpus.size(),0);
    for (size_t i=0;i<c.entries;++i) {
        t.initial[i]=1; t.initial_keys.push_back(t.corpus[i]); t.initial_raw_bytes+=t.corpus[i].size();
    }
    t.initial_keys=sorted(std::move(t.initial_keys)); t.final=t.initial;
    std::vector<size_t> live(c.entries), deleted;
    for (size_t i=0;i<c.entries;++i) live[i]=i;
    size_t next_new=c.entries;
    for (size_t i=0;i<c.mutations;++i) {
        const bool present=i%2; size_t id;
        if (!present) {
            const size_t slot=rng()%live.size(); id=live[slot]; live[slot]=live.back();live.pop_back();
            deleted.push_back(id); ++t.deletes;
        } else {
            if (!deleted.empty() && rng()%4==0) {
                const size_t slot=rng()%deleted.size();id=deleted[slot];deleted[slot]=deleted.back();deleted.pop_back();++t.reinserts;
            } else { id=next_new++; ++t.new_keys; }
            live.push_back(id);++t.adds;
        }
        check(bool(t.final[id])!=present,"not an actual mutation"); t.final[id]=present;
        t.mutations.push_back({id,present});t.digest.bytes(t.corpus[id]);t.digest.number(present);
        for (size_t q=0;q<c.lookups_per_update;++q) {
            const size_t probe=rng()%t.corpus.size();t.queries.push_back(probe);t.expected.push_back(t.final[probe]);
            t.digest.bytes(t.corpus[probe]);t.digest.number(t.final[probe]);
        }
    }
    for (size_t i=0;i<t.final.size();++i) if (t.final[i]) t.final_raw_bytes+=t.corpus[i].size();
    return t;
}
struct Lookup { double mixed_ns=0,positive_ns=0,negative_ns=0;size_t checks=0; };
static Lookup lookup_phase(const Config& c,const Trace& t,exactkeys::Certificate& rep,
                           const std::vector<uint8_t>& oracle,uint64_t seq) {
    std::vector<size_t> live,absent;
    for (size_t i=0;i<oracle.size();++i) (oracle[i]?live:absent).push_back(i);
    check(!live.empty() && !absent.empty(),"lookup fixture needs both outcomes");
    std::mt19937_64 rng(c.seed+7169);Lookup result;
    for (unsigned phase=0;phase<3;++phase) {
        std::vector<size_t> queries;queries.reserve(c.queries);
        std::vector<uint8_t> expected,observed(c.queries);expected.reserve(c.queries);
        for (size_t i=0;i<c.queries;++i) {
            const bool present=phase==1 || (phase==0 && i%2==0);
            const auto& ids=present ? live:absent;queries.push_back(ids[rng()%ids.size()]);expected.push_back(present);
        }
        const auto start=Clock::now();
        for (size_t i=0;i<queries.size();++i) observed[i]=rep.contains(t.corpus[queries[i]],seq);
        const double ns=elapsed(start)*1e9/c.queries;
        check(observed==expected,"pure lookup oracle mismatch");result.checks+=queries.size();
        if (!phase) result.mixed_ns=ns; else if (phase==1) result.positive_ns=ns; else result.negative_ns=ns;
    }
    return result;
}
static exactkeys::Memory maximum(exactkeys::Memory a,exactkeys::Memory b) {
    return {std::max(a.requested,b.requested),std::max(a.usable,b.usable)};
}
struct Measurement {
    double kernel=0,merge_seconds=0,wall=0;
    std::vector<double> pauses;
    exactkeys::Memory initial{},final{},base{},overlay{},peak{},update_peak{},resident_peak{};
    size_t final_live=0;
};
static Measurement execute(const Config& c,const Trace& t,exactkeys::Certificate& rep,bool mixed) {
    Measurement m;m.initial=rep.memory();m.base=rep.base_memory();m.overlay=rep.overlay_memory();m.peak=m.initial;m.resident_peak=m.initial;
    std::vector<uint8_t> observed(mixed ? t.queries.size():0);
    const auto wall=Clock::now();
    for (size_t begin=0;begin<c.mutations;) {
        const size_t end=std::min(begin+c.merge_every,c.mutations);
        const auto start=Clock::now();
        for (size_t i=begin;i<end;++i) {
            const auto& op=t.mutations[i];rep.set(t.corpus[op.id],op.present,i+1);
            // memory() returns cached ownership, so every mutation's resident
            // maximum is captured without walking the dictionary or buckets.
            m.resident_peak=maximum(m.resident_peak,rep.memory());
            if (mixed) for (size_t j=i*c.lookups_per_update;j<(i+1)*c.lookups_per_update;++j)
                observed[j]=rep.contains(t.corpus[t.queries[j]],i+1);
        }
        m.kernel+=elapsed(start);
        m.peak=maximum(m.peak,rep.memory());m.update_peak=maximum(m.update_peak,rep.last_update_peak());
        const auto merge_start=Clock::now();rep.freeze();rep.merge(end);const double duration=elapsed(merge_start);
        m.merge_seconds+=duration;m.pauses.push_back(duration);m.peak=maximum(m.peak,rep.last_merge_peak());begin=end;
    }
    m.wall=elapsed(wall);m.final=rep.memory();m.final_live=rep.live_count();
    m.peak=maximum(m.peak,maximum(m.final,m.update_peak));
    if (mixed) check(observed==t.expected,"mixed lookup oracle mismatch");
    size_t live=0;
    for (size_t i=0;i<t.corpus.size();++i) { live+=t.final[i];check(rep.current(t.corpus[i])==bool(t.final[i]),"final corpus oracle mismatch"); }
    check(live==rep.live_count(),"final live count mismatch");return m;
}
static double quantile(std::vector<double> values,double q) {
    if (values.empty()) return 0;
    std::sort(values.begin(),values.end());return values[size_t(std::ceil(values.size()*q))-1];
}
static void timing(std::ostream& out,const Measurement& m,size_t mutations,size_t lookups) {
    out << "{\"kernel_seconds\":" << m.kernel << ",\"merge_seconds\":" << m.merge_seconds
        << ",\"wall_seconds_with_external_accounting\":" << m.wall
        << ",\"operations_per_second_including_merges\":" << (mutations+lookups)/(m.kernel+m.merge_seconds)
        << ",\"ns_per_mutation_including_associated_lookups_and_merges\":" << (m.kernel+m.merge_seconds)*1e9/mutations
        << ",\"merge_count\":" << m.pauses.size()
        << ",\"merge_p50_ms\":" << quantile(m.pauses,.5)*1e3
        << ",\"merge_max_ms\":" << quantile(m.pauses,1)*1e3 << "}";
}
static void run(const Config& c,std::ostream& out) {
    const auto trace=make_trace(c);
    const auto build=Clock::now();auto rep=std::make_unique<exactkeys::Certificate>(trace.initial_keys,c.restart_every,c.max_key_bytes,c.merge_every,encoding(c));
    const double build_seconds=elapsed(build);
    const auto before=lookup_phase(c,trace,*rep,trace.initial,0);
    const auto mixed=execute(c,trace,*rep,true);
    const auto after=lookup_phase(c,trace,*rep,trace.final,c.mutations);
    rep.reset();rep=std::make_unique<exactkeys::Certificate>(trace.initial_keys,c.restart_every,c.max_key_bytes,c.merge_every,encoding(c));
    const auto update=execute(c,trace,*rep,false);
    out << std::setprecision(17) << "{\"status\":\"PASS\",\"config\":{"
        << "\"entries\":" << c.entries << ",\"mutations\":" << c.mutations << ",\"queries\":" << c.queries
        << ",\"merge_every\":" << c.merge_every << ",\"restart_every\":" << c.restart_every
        << ",\"max_key_bytes\":" << c.max_key_bytes << ",\"lookups_per_update\":" << c.lookups_per_update
        << ",\"seed\":" << c.seed << ",\"dataset\":\"" << c.dataset << "\",\"method\":\"" << c.method << "\"},"
        << "\"scope\":\"arbitrary actual key content; exact equality; standalone serial memory prototype; no disk, native FK, durability or concurrent reclamation\","
        << "\"trace_fnv1a64\":\"" << std::hex << trace.digest.value << std::dec << "\","
        << "\"raw_initial_key_bytes\":" << trace.initial_raw_bytes
        << ",\"raw_final_key_bytes\":" << trace.final_raw_bytes
        << ",\"initial_mean_key_bytes\":" << double(trace.initial_raw_bytes)/c.entries
        << ",\"additions\":" << trace.adds << ",\"deletions\":" << trace.deletes
        << ",\"reinsertion_additions\":" << trace.reinserts << ",\"new_content_additions\":" << trace.new_keys
        << ",\"final_live_entries\":" << mixed.final_live << ",\"build_seconds\":" << build_seconds
        << ",\"lookup_before_mixed_ns\":" << before.mixed_ns
        << ",\"lookup_after_mixed_ns\":" << after.mixed_ns
        << ",\"lookup_after_positive_ns\":" << after.positive_ns
        << ",\"lookup_after_negative_ns\":" << after.negative_ns
        << ",\"memory\":{\"initial_requested_bytes\":" << mixed.initial.requested
        << ",\"initial_usable_bytes\":" << mixed.initial.usable
        << ",\"initial_base_requested_bytes\":" << mixed.base.requested
        << ",\"initial_overlay_requested_bytes\":" << mixed.overlay.requested
        << ",\"final_requested_bytes\":" << mixed.final.requested
        << ",\"initial_bytes_per_live\":" << double(mixed.initial.requested)/c.entries
        << ",\"initial_bits_per_live\":" << 8.0*mixed.initial.requested/c.entries
        << ",\"final_bytes_per_live\":" << double(mixed.final.requested)/mixed.final_live
        << ",\"resident_peak_between_merges_bytes\":" << mixed.resident_peak.requested
        << ",\"resident_peak_between_merges_bytes_per_initial_live\":" << double(mixed.resident_peak.requested)/c.entries
        << ",\"update_merge_peak_requested_bytes\":" << mixed.peak.requested
        << ",\"update_merge_peak_usable_bytes\":" << mixed.peak.usable
        << ",\"update_merge_peak_bytes_per_initial_live\":" << double(mixed.peak.requested)/c.entries
        << ",\"update_peak_requested_bytes\":" << mixed.update_peak.requested
        << ",\"resident_to_raw_key_bytes\":" << double(mixed.initial.requested)/trace.initial_raw_bytes << "},"
        << "\"correctness\":{\"false_positives\":0,\"false_negatives_current_supported\":0,"
        << "\"positive_coverage_current_supported\":1,\"mixed_queries_checked\":" << trace.queries.size()
        << ",\"pure_queries_checked\":" << before.checks+after.checks
        << ",\"final_corpus_keys_checked\":" << trace.corpus.size()*2 << "},\"mixed\":";
    timing(out,mixed,c.mutations,trace.queries.size());out << ",\"updates_only\":";timing(out,update,c.mutations,0);out << "}\n";
}
int main(int argc,char** argv) {
    try {
        Config c;bool tests=false;
        for (int i=1;i<argc;++i) {
            const std::string flag=argv[i];if (flag=="--self-test") {tests=true;continue;}
            check(i+1<argc,"missing option value");const std::string value=argv[++i];
            if(flag=="--entries")c.entries=std::stoull(value);
            else if(flag=="--mutations")c.mutations=std::stoull(value);
            else if(flag=="--queries")c.queries=std::stoull(value);
            else if(flag=="--merge-every")c.merge_every=std::stoull(value);
            else if(flag=="--restart-every")c.restart_every=std::stoull(value);
            else if(flag=="--max-key-bytes")c.max_key_bytes=std::stoull(value);
            else if(flag=="--lookups-per-update")c.lookups_per_update=std::stoull(value);
            else if(flag=="--seed")c.seed=std::stoull(value);
            else if(flag=="--dataset")c.dataset=value;
            else if(flag=="--method")c.method=value;
            else if(flag=="--output")c.output=value;
            else throw std::invalid_argument("unknown option: "+flag);
        }
        if(tests){self_test();std::cout<<"{\"status\":\"PASS\",\"self_test\":true}\n";return 0;}
        check(c.entries>=100 && c.mutations>0 && c.mutations%2==0 && c.queries>0 && c.merge_every>0 &&
              c.restart_every>0 && c.max_key_bytes==4096 && c.lookups_per_update<=100,"invalid fixture settings");
        check(c.dataset=="random_mixed" || c.dataset=="random_4096" || c.dataset=="shared_prefix" || c.dataset=="uint64_sparse","unknown dataset");
        check(c.method=="compressed" || c.method=="plain","unknown method");
        std::ofstream file;if(!c.output.empty()){file.open(c.output);check(bool(file),"output open failed");}
        auto& out=c.output.empty()?std::cout:file;run(c,out);check(bool(out),"output write failed");return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
