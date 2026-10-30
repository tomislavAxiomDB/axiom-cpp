// Standalone CPU/memory experiment. No native Axiom paths or engine settings.
#include "research_positive_membership.h"
#include "research_positive_membership_tests.h"
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <type_traits>

using Clock = std::chrono::steady_clock;
static double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Config {
    uint64_t domain=100003, mutations=4000, queries=20000, merge_every=1000;
    uint64_t seed=42001, lookups_per_update=9;
    double density=.99;
    std::string key_kind="integer", method="certificate", pattern="balanced", output;
};

// A supplied, exactly checked finite domain. This experiment does not discover
// templates or claim coverage of arbitrary strings. Length is part of identity.
struct StringKey { std::array<char, 24> bytes{}; uint8_t size=0; };
struct Model {
    uint64_t domain;
    std::array<char, 5> prefix{{'a','c','c','t','/'}};
    bool decode(uint64_t key, uint64_t& id) const {
        id=key; return id<domain;
    }
    bool decode(const StringKey& key, uint64_t& id) const {
        if (key.size<=prefix.size() || key.size>key.bytes.size() ||
            std::memcmp(key.bytes.data(), prefix.data(), prefix.size())) return false;
        const char* first=key.bytes.data()+prefix.size();
        const char* last=key.bytes.data()+key.size;
        if (*first=='0' && last-first!=1) return false;
        id=0;
        for (const char* p=first; p!=last; ++p) {
            if (*p<'0' || *p>'9') return false;
            const unsigned digit=static_cast<unsigned>(*p-'0');
            if (id>(UINT64_MAX-digit)/10) return false;
            id=id*10+digit;
        }
        return id<domain;
    }
};
template<class Key> static Key key_for(uint64_t id) {
    if constexpr(std::is_same_v<Key,uint64_t>) return id;
    else {
        Key key;
        std::memcpy(key.bytes.data(), "acct/", 5);
        const auto result=std::to_chars(key.bytes.data()+5,
                                       key.bytes.data()+key.bytes.size(), id);
        require(result.ec==std::errc{}, "string coordinate too long");
        key.size=static_cast<uint8_t>(result.ptr-key.bytes.data());
        return key;
    }
}
static StringKey string_key(const std::string& text) {
    require(text.size()<=24, "test string too long");
    StringKey key; key.size=static_cast<uint8_t>(text.size());
    std::memcpy(key.bytes.data(), text.data(), text.size()); return key;
}
static void parser_tests() {
    Model model{100000}; uint64_t id=0;
    for (const auto& text : {"", "acct/", "acct/00", "acct/01", "acct/-1",
            "acct/+1", "acct/1x", "acct/1/", "acct/100000", "Acct/1",
            "acct/9999999999999999999", "other/1"})
        require(!model.decode(string_key(text),id), "parser accepted unsupported key");
    require(!model.decode(string_key(std::string("acct/1\0x",8)),id),
            "parser ignored embedded NUL");
    for (uint64_t value : {0ULL,1ULL,9ULL,10ULL,99999ULL})
        require(model.decode(key_for<StringKey>(value),id) && id==value,
                "parser rejected canonical key");
}

class Representation {
    Model model_;
    std::unique_ptr<positive::Certificate> certificate_;
    std::vector<uint64_t> bitmap_;
    uint64_t live_=0;
public:
    Representation(const Config& c, const std::vector<uint8_t>& occupancy)
        : model_{c.domain} {
        if (c.method!="bitmap") {
            certificate_=std::make_unique<positive::Certificate>(c.domain, occupancy,
                         0, c.merge_every, c.method=="bitmap_overlay");
        } else {
            bitmap_.resize((c.domain+63)/64);
            for (uint64_t i=0; i<c.domain; ++i) if (occupancy[i]) {
                bitmap_[i/64]|=uint64_t{1}<<(i%64); ++live_;
            }
        }
    }
    template<class Key> bool lookup(const Key& key, uint64_t seq) const {
        uint64_t id;
        if (!model_.decode(key,id)) return false;
        return certificate_ ? certificate_->contains(id,seq) : current(id);
    }
    bool current(uint64_t id) const {
        if (id>=model_.domain) return false;
        return certificate_ ? certificate_->current(id) :
                              ((bitmap_[id/64]>>(id%64))&1);
    }
    template<class Key> void set(const Key& key, bool present, uint64_t seq) {
        uint64_t id;
        require(model_.decode(key,id), "mutation key outside domain");
        if (certificate_) certificate_->set(id,present,seq);
        else {
            const uint64_t mask=uint64_t{1}<<(id%64);
            const bool before=(bitmap_[id/64]&mask)!=0;
            if (present) bitmap_[id/64]|=mask; else bitmap_[id/64]&=~mask;
            if (before!=present) { if (present) ++live_; else --live_; }
        }
    }
    bool merges() const { return bool(certificate_); }
    void merge(uint64_t seq) { if (certificate_) { certificate_->freeze(); certificate_->merge(seq); } }
    uint64_t live() const { return certificate_ ? certificate_->live_count() : live_; }
    positive::Memory memory() const {
        positive::Memory m{sizeof(*this),sizeof(*this)};
#if defined(__GLIBC__)
        // Representation is always individually heap allocated by run().
        m.usable=malloc_usable_size(const_cast<Representation*>(this));
#endif
        m+=positive::VectorMemory(bitmap_);
        if (certificate_) {
            m+=certificate_->memory();
#if defined(__GLIBC__)
            m.usable+=malloc_usable_size(certificate_.get())-sizeof(positive::Certificate);
#endif
        }
        return m;
    }
    positive::Memory base() const {
        return certificate_ ? certificate_->base_memory() : positive::VectorMemory(bitmap_);
    }
    positive::Memory overlay() const {
        return certificate_ ? certificate_->overlay_memory() : positive::Memory{};
    }
    positive::Memory peak() const {
        if (!certificate_) return memory();
        positive::Memory m{certificate_->last_merge_peak_requested()+sizeof(*this),
                           certificate_->last_merge_peak_usable()+sizeof(*this)};
#if defined(__GLIBC__)
        m.usable+=malloc_usable_size(certificate_.get())-sizeof(positive::Certificate);
        m.usable+=malloc_usable_size(const_cast<Representation*>(this))-sizeof(*this);
#endif
        return m;
    }
    uint64_t scanned() const { return certificate_ ? certificate_->last_merge_scanned_slots() : 0; }
    uint64_t rebuilt() const { return certificate_ ? certificate_->last_merge_rebuilt_blocks() : 0; }
};

struct Digest {
    uint64_t value=14695981039346656037ULL;
    void add(uint64_t n) { for (unsigned b=0;b<8;++b) { value^=(n>>(b*8))&255; value*=1099511628211ULL; } }
};
template<class Key> struct Mutation { Key key; bool present; };
template<class Key> struct Trace {
    std::vector<uint8_t> initial, final, expected;
    std::vector<Mutation<Key>> mutations;
    std::vector<Key> queries;
    uint64_t initial_live=0, final_live=0, adds=0, deletes=0, reinserts=0;
    Digest digest;
};
template<class Key> static Trace<Key> make_trace(const Config& c) {
    Trace<Key> t;
    t.initial_live=static_cast<uint64_t>(std::floor(static_cast<long double>(c.domain)*c.density+1e-8L));
    require(t.initial_live && t.initial_live<c.domain,"density must leave present and absent keys");
    require(c.pattern!="add" || c.mutations<=c.domain-t.initial_live,"too many insertions");
    require(c.pattern!="delete" || c.mutations<=t.initial_live,"too many deletions");
    std::mt19937_64 rng(c.seed);
    t.initial.assign(c.domain,1);
    for (uint64_t removed=0; removed<c.domain-t.initial_live;) {
        const auto id=rng()%c.domain;
        if (t.initial[id]) { t.initial[id]=0; ++removed; }
    }
    t.final=t.initial;
    std::vector<uint8_t> seen=t.initial;
    t.mutations.reserve(c.mutations);
    t.queries.reserve(c.mutations*c.lookups_per_update);
    t.expected.reserve(c.mutations*c.lookups_per_update);
    for (uint64_t i=0;i<c.mutations;++i) {
        const bool present=c.pattern=="add" || (c.pattern=="balanced" && i%2);
        uint64_t id;
        do { id=rng()%c.domain; } while (bool(t.final[id])==present);
        if (present) { ++t.adds; if (seen[id]) ++t.reinserts; seen[id]=1; } else ++t.deletes;
        t.final[id]=present;
        t.mutations.push_back({key_for<Key>(id),present});
        t.digest.add(id); t.digest.add(present);
        for (uint64_t q=0;q<c.lookups_per_update;++q) {
            const auto query=rng()%c.domain;
            t.queries.push_back(key_for<Key>(query));
            t.expected.push_back(t.final[query]);
            t.digest.add(query); t.digest.add(t.final[query]);
        }
    }
    t.final_live=t.initial_live+t.adds-t.deletes;
    return t;
}

struct LookupResult { double seconds=0, ns=0; uint64_t positives=0, unsupported=0; };
template<class Key> static LookupResult lookup_phase(const Config& c,
        const Representation& rep, const std::vector<uint8_t>& oracle, uint64_t seq,
        bool include_outside=true) {
    std::mt19937_64 rng(c.seed+919);
    std::vector<Key> keys; keys.reserve(c.queries);
    std::vector<uint8_t> expected, observed(c.queries); expected.reserve(c.queries);
    for (uint64_t i=0;i<c.queries;++i) {
        const uint64_t id=rng()%c.domain;
        const bool outside=include_outside && i%2;
        keys.push_back(key_for<Key>(outside ? id+c.domain : id));
        expected.push_back(outside ? 0 : oracle[id]);
    }
    auto start=Clock::now();
    for (uint64_t i=0;i<c.queries;++i) observed[i]=rep.lookup(keys[i],seq);
    LookupResult r; r.seconds=seconds(start); r.ns=r.seconds*1e9/c.queries;
    for (uint64_t i=0;i<c.queries;++i) {
        require(observed[i]==expected[i],"lookup oracle mismatch"); r.positives+=observed[i];
    }
    r.unsupported=include_outside ? c.queries/2 : 0;
    return r;
}

struct Measurement {
    double kernel=0, merge_seconds=0, wall=0;
    std::vector<double> pauses;
    uint64_t merges=0, scanned=0, rebuilt=0, peak_live=0;
    positive::Memory peak{}, initial{}, final{}, base_initial{}, base_final{}, overlay{};
    double max_requested_per_live=0, max_usable_per_live=0;
    void observe(positive::Memory m,uint64_t live) {
        if (m.requested>peak.requested) { peak.requested=m.requested; peak_live=live; }
        peak.usable=std::max(peak.usable,m.usable);
        if (live) {
            max_requested_per_live=std::max(max_requested_per_live,double(m.requested)/live);
            max_usable_per_live=std::max(max_usable_per_live,double(m.usable)/live);
        }
    }
};
template<class Key> static Measurement execute(const Config& c,const Trace<Key>& trace,
                                               Representation& rep,bool mixed) {
    Measurement m; m.initial=rep.memory(); m.base_initial=rep.base(); m.overlay=rep.overlay();
    m.observe(m.initial,rep.live());
    std::vector<uint8_t> observed(mixed ? trace.queries.size() : 0);
    const auto wall_start=Clock::now();
    for (uint64_t begin=0;begin<c.mutations;) {
        const auto end=std::min(c.mutations,begin+c.merge_every);
        const auto kernel_start=Clock::now();
        for (uint64_t i=begin;i<end;++i) {
            rep.set(trace.mutations[i].key,trace.mutations[i].present,i+1);
            if (mixed) for (uint64_t q=i*c.lookups_per_update;q<(i+1)*c.lookups_per_update;++q)
                observed[q]=rep.lookup(trace.queries[q],i+1);
        }
        m.kernel+=seconds(kernel_start);
        m.observe(rep.memory(),rep.live());
        if (rep.merges()) {
            const auto merge_start=Clock::now(); rep.merge(end);
            const double elapsed=seconds(merge_start);
            m.merge_seconds+=elapsed; m.pauses.push_back(elapsed); ++m.merges;
            m.scanned+=rep.scanned(); m.rebuilt+=rep.rebuilt();
            m.observe(rep.peak(),rep.live());
        }
        m.observe(rep.memory(),rep.live());
        begin=end;
    }
    m.wall=seconds(wall_start); m.final=rep.memory(); m.base_final=rep.base();
    if (mixed) require(observed==trace.expected,"mixed lookup oracle mismatch");
    require(rep.live()==trace.final_live,"live count mismatch");
    for (uint64_t id=0;id<c.domain;++id)
        require(rep.current(id)==bool(trace.final[id]),"final exhaustive oracle mismatch");
    return m;
}
static double quantile(std::vector<double> values,double q) {
    if (values.empty()) return 0;
    std::sort(values.begin(),values.end());
    return values[static_cast<size_t>(std::ceil(q*values.size()))-1];
}
static void memory_json(std::ostream& out,const Measurement& m,uint64_t initial_live,uint64_t final_live) {
    out << "{\"initial_requested_bytes\":" << m.initial.requested
        << ",\"initial_usable_bytes\":" << m.initial.usable
        << ",\"final_requested_bytes\":" << m.final.requested
        << ",\"final_usable_bytes\":" << m.final.usable
        << ",\"base_initial_requested_bytes\":" << m.base_initial.requested
        << ",\"base_final_requested_bytes\":" << m.base_final.requested
        << ",\"overlay_reserved_requested_bytes\":" << m.overlay.requested
        << ",\"initial_requested_bytes_per_live\":" << double(m.initial.requested)/initial_live
        << ",\"initial_usable_bytes_per_live\":" << double(m.initial.usable)/initial_live
        << ",\"initial_requested_bits_per_live\":" << 8.0*m.initial.requested/initial_live
        << ",\"final_requested_bytes_per_live\":" << double(m.final.requested)/final_live
        << ",\"peak_requested_bytes\":" << m.peak.requested
        << ",\"peak_usable_bytes\":" << m.peak.usable
        << ",\"peak_live_entries\":" << m.peak_live
        << ",\"max_requested_bytes_per_live\":" << m.max_requested_per_live
        << ",\"max_usable_bytes_per_live\":" << m.max_usable_per_live << "}";
}
static void timing_json(std::ostream& out,const Measurement& m,uint64_t mutations,uint64_t queries) {
    out << "{\"kernel_seconds\":" << m.kernel << ",\"merge_seconds\":" << m.merge_seconds
        << ",\"wall_seconds_including_accounting\":" << m.wall
        << ",\"mutations_per_second_including_merges\":" << mutations/(m.kernel+m.merge_seconds)
        << ",\"operations_per_second_including_merges\":" << (mutations+queries)/(m.kernel+m.merge_seconds)
        << (queries ? ",\"ns_per_mutation_with_associated_lookups_excluding_merges\":" :
                      ",\"ns_per_mutation_excluding_merges\":") << m.kernel*1e9/mutations
        << ",\"merge_ns_per_mutation\":" << m.merge_seconds*1e9/mutations
        << ",\"merge_count\":" << m.merges
        << ",\"merge_p50_ms\":" << quantile(m.pauses,.50)*1e3
        << ",\"merge_p95_ms\":" << quantile(m.pauses,.95)*1e3
        << ",\"merge_max_ms\":" << quantile(m.pauses,1)*1e3
        << ",\"merge_rebuilt_blocks\":" << m.rebuilt
        << ",\"merge_scanned_domain_slots\":" << m.scanned << "}";
}
template<class Key> static void run(const Config& c,std::ostream& out) {
    const auto trace=make_trace<Key>(c);
    const auto build_start=Clock::now();
    auto rep=std::make_unique<Representation>(c,trace.initial);
    const double build_seconds=seconds(build_start);
    const auto before=lookup_phase<Key>(c,*rep,trace.initial,0);
    const auto supported_before=lookup_phase<Key>(c,*rep,trace.initial,0,false);
    const auto mixed=execute(c,trace,*rep,true);
    const auto after=lookup_phase<Key>(c,*rep,trace.final,c.mutations);
    const auto supported_after=lookup_phase<Key>(c,*rep,trace.final,c.mutations,false);
    // Fresh replay isolates mutation work. The mixed run above is the primary
    // end-to-end result; neither measurement includes trace/oracle generation.
    rep.reset(); rep=std::make_unique<Representation>(c,trace.initial);
    const auto updates=execute(c,trace,*rep,false);
    uint64_t unsupported_checks=0;
    if constexpr(std::is_same_v<Key,StringKey>) {
        std::mt19937_64 rng(c.seed+1919);
        for (uint64_t i=0;i<100000;++i) {
            StringKey key; key.size=static_cast<uint8_t>(1+rng()%24);
            for (unsigned j=0;j<key.size;++j) key.bytes[j]=static_cast<char>(rng());
            key.bytes[0]='!'; // Disjoint, arbitrary suffix bytes; full length checked.
            require(!rep->lookup(key,c.mutations),"unsupported bytes accepted"); ++unsupported_checks;
        }
    }
    out << std::setprecision(17) << "{\"status\":\"PASS\",\"config\":{"
        << "\"domain\":" << c.domain << ",\"density\":" << c.density
        << ",\"mutations\":" << c.mutations << ",\"queries\":" << c.queries
        << ",\"merge_every\":" << c.merge_every << ",\"seed\":" << c.seed
        << ",\"key_kind\":\"" << c.key_kind << "\",\"method\":\"" << c.method
        << "\",\"lookups_per_update\":" << c.lookups_per_update
        << ",\"pattern\":\"" << c.pattern << "\"},"
        << "\"scope\":\"serial current-snapshot CPU/memory fixture; synchronous in-place block merges; supplied exact domain; no database IO, WAL, commit locking, domain learning, or RCU generation retention\","
        << "\"memory_peak_scope\":\"tracked update/merge owned capacities and scratch, not construction or allocator arena metadata\","
        << "\"codec\":\"" << (c.method=="certificate" ? "adaptive sparse-u16 minority or bitmap" : "bitmap") << "\","
        << "\"trace_fnv1a64\":\"" << std::hex << trace.digest.value << std::dec << "\","
        << "\"initial_live_entries\":" << trace.initial_live << ",\"final_live_entries\":" << trace.final_live
        << ",\"additions\":" << trace.adds << ",\"deletions\":" << trace.deletes
        << ",\"reinsertion_additions\":" << trace.reinserts
        << ",\"build_seconds\":" << build_seconds
        << ",\"lookup_half_outside_before_ns\":" << before.ns
        << ",\"lookup_half_outside_after_ns\":" << after.ns
        << ",\"lookup_in_domain_before_ns\":" << supported_before.ns
        << ",\"lookup_in_domain_after_ns\":" << supported_after.ns
        << ",\"lookup_before_positives\":" << before.positives
        << ",\"lookup_after_positives\":" << after.positives
        << ",\"lookup_outside_domain_each_phase\":" << before.unsupported
        << ",\"correctness\":{\"false_positives\":0,\"false_negatives_current_supported\":0,"
        << "\"current_supported_positive_coverage\":1,\"unsupported_byte_keys_checked\":" << unsupported_checks
        << ",\"unsupported_byte_positive_coverage\":0,\"final_exhaustive_slots_checked_per_replay\":" << c.domain
        << ",\"mixed_queries_checked\":" << trace.queries.size() << "},\"memory\":";
    memory_json(out,mixed,trace.initial_live,trace.final_live);
    out << ",\"mixed\":"; timing_json(out,mixed,c.mutations,trace.queries.size());
    out << ",\"updates_only\":"; timing_json(out,updates,c.mutations,0);
    out << "}\n";
}
int main(int argc,char** argv) {
    try {
        Config c; bool self_test=false;
        for (int i=1;i<argc;++i) {
            const std::string arg=argv[i];
            if (arg=="--self-test") { self_test=true; continue; }
            require(i+1<argc,"missing argument value"); const std::string value=argv[++i];
            if (arg=="--domain") c.domain=std::stoull(value);
            else if (arg=="--density") c.density=std::stod(value);
            else if (arg=="--mutations") c.mutations=std::stoull(value);
            else if (arg=="--queries") c.queries=std::stoull(value);
            else if (arg=="--merge-every") c.merge_every=std::stoull(value);
            else if (arg=="--seed") c.seed=std::stoull(value);
            else if (arg=="--lookups-per-update") c.lookups_per_update=std::stoull(value);
            else if (arg=="--key-kind") c.key_kind=value;
            else if (arg=="--method") c.method=value;
            else if (arg=="--pattern") c.pattern=value;
            else if (arg=="--output") c.output=value;
            else throw std::invalid_argument("unknown option: "+arg);
        }
        if (self_test) {
            run_positive_membership_tests(); parser_tests();
            std::cout << "{\"status\":\"PASS\",\"self_test\":true}\n"; return 0;
        }
        require(c.domain>=2 && c.domain<=1000000000 && c.mutations && c.queries && c.merge_every,
                "invalid fixture size");
        require(c.density>0 && c.density<1,"density outside (0,1)");
        require(c.lookups_per_update<=100 && c.mutations<=100000000,"trace too large");
        require(c.key_kind=="integer" || c.key_kind=="string","unknown key kind");
        require(c.method=="certificate" || c.method=="bitmap" || c.method=="bitmap_overlay","unknown method");
        require(c.pattern=="balanced" || c.pattern=="add" || c.pattern=="delete","unknown mutation pattern");
        std::ofstream file;
        if (!c.output.empty()) { file.open(c.output); require(bool(file),"cannot open output"); }
        auto& out=c.output.empty() ? std::cout : file;
        if (c.key_kind=="integer") run<uint64_t>(c,out); else run<StringKey>(c,out);
        require(bool(out),"output write failed");
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
