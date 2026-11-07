#include "order_engines.h"
#ifdef AXIOM_RELATIONAL_MYROCKS
#include "myrocks_engine.h"
#endif
#ifdef AXIOM_RELATIONAL_SQLITE
#include "sqlite_engine.h"
#endif
#include <limits>
#include <numeric>
#include <optional>

namespace {
namespace c = relational_comparison;
namespace r = axiom::relational;
uint64_t Mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL; return x ^ (x >> 31);
}
Json ReadJson(const std::string& path) { std::ifstream input(path); Require(bool(input), "JSON input missing"); Json value; input >> value; return value; }
struct Profile {
    Json plan, mixed;
    c::Shape shape;
    SemanticEngine::Settings settings;
    bool production;
    size_t loaders, callers;
    uint64_t threshold, queries, validation_keys, warmup_ns, measure_ns, seed;
    std::array<uint64_t,5> weights{};
    std::optional<c::IndexBuild> index_build; uint64_t index_samples=0; bool index_full_count=true;
    explicit Profile(const std::string& path) : plan(ReadJson(path)) {
        const auto& s = plan.at("shape");
        shape = {s.at("warehouses"),s.at("districts"),s.at("customers"),s.at("items"),
            s.at("initial_orders"),s.at("lines"),s.at("stock_window"),s.at("value_bytes")}; shape.Validate();
        production = plan.at("profile") == "validated-production-v1";
        Require(production || plan.at("profile") == "correctness-fixture", "explicit profile required");
        mixed = ReadJson(plan.at("mixed_profile"));
        Require(mixed.at("profile") == "relational-mixed-v1", "unknown mixed profile");
        loaders = plan.at("loaders"); callers = mixed.at("transaction_callers");
        threshold = s.at("stock_threshold"); queries = plan.at("queries"); validation_keys = plan.at("validation_keys");
        Require(loaders && loaders <= 16 && callers && callers <= 96 && threshold && queries && validation_keys,
                "invalid comparison callers/validation");
        const uint64_t warm = mixed.at("warmup_seconds"), measure = mixed.at("measurement_seconds");
        // Longer reliability runs opt in explicitly. Ordinary comparison plans
        // retain their fixed duration and all production configuration checks.
        uint64_t expected_measure = 1800;
        if (plan.contains("sustained_measurement_seconds")) {
            Require(production && plan.at("sustained_measurement_seconds").is_number_unsigned(),
                    "sustained duration requires an unsigned production duration");
            expected_measure = plan.at("sustained_measurement_seconds");
            Require(expected_measure >= 1800, "sustained duration cannot shorten the production measurement");
        }
        Require(warm <= UINT64_MAX/1000000000 && measure <= UINT64_MAX/1000000000-warm, "duration overflow");
        warmup_ns = warm*1000000000; measure_ns = measure*1000000000; seed = mixed.at("seed");
        uint64_t cumulative = 0;
        for (size_t n=0;n<weights.size();++n) {
            const uint64_t weight=mixed.at("weights").at(c::kind_names[n]);
            Require(weight && weight <= UINT64_MAX-cumulative,"invalid operation weight"); weights[n]=cumulative+=weight;
        }
        Require(mixed.at("sample_seconds") == 1, "preserve one-second mixed samples");
        if (plan.contains("index_build")) {
            // M9 large online-index evaluation: one new order_lines index, built
            // idle after load and again online from the start of measurement.
            const auto& spec = plan.at("index_build");
            Require(spec.at("table") == "order_lines" && spec.at("columns").at(0) == "i",
                "index build validation derives per-item order_lines counts");
            index_build = c::IndexBuild{spec.at("name"), spec.at("columns").get<std::vector<std::string>>()};
            index_samples = spec.at("samples");
            index_full_count = spec.value("full_count", true);
            Require(!index_build->name.empty() && index_samples, "invalid index build plan");
        }
        const auto profile = ReadJson(plan.at("engine_profile"));
        const auto expected = profile.at("engines").at("axiom");
        settings=SemanticEngine::BuildSettings(plan.at("axiom_path"),expected,production,profile.at("raw_capacity_bytes"),true);
        if (production) {
            const auto actual=SemanticEngine::Configuration(settings);
            if (actual != expected) throw std::runtime_error("Axiom configuration drift: "+Json::diff(expected,actual).dump());
            Require(shape.records==999561142 && shape.warehouses==1922 && shape.districts==10 &&
                shape.customers==3000 && shape.items==100000 && shape.initial_orders==3000 && shape.lines==10 &&
                shape.stock_window==20 && shape.value_bytes==128 && threshold==20 && loaders==16 && callers==96 &&
                warm==600 && measure==expected_measure && queries==10000 && validation_keys==10000 && seed==20261007 &&
                weights==std::array<uint64_t,5>{45,88,92,96,100}, "representative workload configuration drift");
            const auto allowance = plan.at("memory_allowance");
            Require(allowance=="existing-unlimited" ||
                (((allowance=="bounded-postgresql-v1" && plan.at("engine")=="postgresql") ||
                  (allowance=="bounded-sqlite-v1" && plan.at("engine")=="sqlite")) &&
                 plan.at("memory_max_bytes").is_number_unsigned() &&
                 plan.at("memory_max_bytes").get<uint64_t>()>0 &&
                 plan.at("memory_max_bytes").get<uint64_t>()<=uint64_t{INT64_MAX} &&
                 plan.at("memory_swap_max_bytes")==0), "unapproved memory allowance change");
        } else Require(shape.records<=100003 && warm==0 && measure==0, "fixture profile cannot make a performance run");
    }
    c::Request Request(uint64_t ordinal) const {
        const auto ticket=Mix(ordinal^seed)%weights.back();
        return {static_cast<c::Kind>(std::upper_bound(weights.begin(),weights.end(),ticket)-weights.begin()),
            1+Mix(ordinal)%shape.warehouses,1+Mix(ordinal^0xaed2b19f)%shape.districts,
            1+Mix(ordinal^0xf129d348)%shape.customers,1+Mix(ordinal^0x49271ac5)%500000,ordinal+1};
    }
};
bool Conflict(const axiom::Status& status) { return status.IsBusy() || status.IsTimedOut() || status.code()==axiom::Status::Code::kAborted; }
struct Count {
    uint64_t attempts=0, committed=0, conflicts=0, empty=0, cents=0;
    Latency latency, successful;
    void Merge(const Count& other) {
        attempts+=other.attempts; committed+=other.committed; conflicts+=other.conflicts; empty+=other.empty;
        cents+=other.cents; latency.Merge(other.latency); successful.Merge(other.successful);
    }
    Json Report(double seconds) const {
        return {{"attempts",attempts},{"committed",committed},{"conflicts",conflicts},{"empty_deliveries",empty},
            {"payment_cents",cents},{"committed_s",committed/seconds},{"latency_attempts",latency.Report()},
            {"latency_committed",successful.Report()}};
    }
};
struct Totals { uint64_t orders=0,payments=0,cents=0,deliveries=0; };
void Add(Totals* total,const c::Request& request,const c::Outcome& outcome) {
    if (request.kind==c::Kind::NewOrder) ++total->orders;
    if (request.kind==c::Kind::Payment) { ++total->payments; total->cents+=request.amount; }
    if (request.kind==c::Kind::Delivery && outcome.order) ++total->deliveries;
}
// Same ordinal distribution, weights, two-stage deadlines, and no retry of
// failed attempts as relational_mixed.cpp. Every committed operation counts.
// at_measurement (optional) starts concurrent maintenance once measurement
// begins, or at the start when there is no warmup; it runs at most once.
// index_rows and index_running (optional) are reported in each one-second sample.
Totals Mixed(c::Engine& db,const Profile& profile,uint64_t ordinal_base=0,
             const std::function<void()>& at_measurement={},const std::atomic<uint64_t>* index_rows=nullptr,
             const std::atomic<bool>* index_running=nullptr) {
    struct alignas(64) Caller {
        std::array<std::array<Count,5>,2> counts;
        std::array<std::array<std::atomic<uint64_t>,5>,2> committed{},attempts{};
        std::array<uint64_t,2> first{},last{};
    };
    auto counters=std::make_unique<Caller[]>(profile.callers);
    std::atomic<bool> start{false},cancel{false}; std::atomic<size_t> ready{0};
    uint64_t begin=0,warm_end=0,end=0; std::vector<std::future<void>> jobs;
    struct Release { std::atomic<bool>& flag; ~Release(){flag.store(true,std::memory_order_release);} } release{start};
    for (size_t caller=0;caller<profile.callers;++caller) jobs.push_back(std::async(std::launch::async,[&,caller] {
        bool announced=false;
        try {
            auto session=db.Connect(); ready.fetch_add(1); announced=true;
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            uint64_t ordinal=ordinal_base+caller;
            for (size_t stage=0;stage<2 && !cancel.load();++stage) {
                auto& counter=counters[caller]; counter.first[stage]=Ns(); const auto deadline=stage?end:warm_end;
                for (uint64_t local=caller; !cancel.load() && (local<profile.queries || Ns()<deadline); local+=profile.callers) {
                    const auto request=profile.Request(ordinal); const auto type=static_cast<size_t>(request.kind);
                    c::Outcome outcome; const auto tick=Ns(); const auto status=session->Execute(request,&outcome);
                    const auto duration=Ns()-tick; auto& count=counter.counts[stage][type]; ++count.attempts; count.latency.Add(duration);
                    if (status.ok()) {
                        ++count.committed; count.successful.Add(duration);
                        if (request.kind==c::Kind::Payment) count.cents+=request.amount;
                        if (request.kind==c::Kind::Delivery && !outcome.order) ++count.empty;
                    } else if (Conflict(status)) ++count.conflicts; else Check(status);
                    counter.committed[stage][type].store(count.committed,std::memory_order_relaxed);
                    counter.attempts[stage][type].store(count.attempts,std::memory_order_relaxed);
                    Require(ordinal<UINT64_MAX-profile.callers,"operation identity exhausted"); ordinal+=profile.callers;
                }
                counter.last[stage]=Ns();
            }
        } catch (...) { cancel.store(true); if (!announced) ready.fetch_add(1); throw; }
    }));
    while (ready.load()!=profile.callers) std::this_thread::yield();
    const auto resources=db.Resources(); begin=Ns(); warm_end=begin+profile.warmup_ns; end=warm_end+profile.measure_ns;
    Emit({{"event","mixed-begin"},{"begin_monotonic_ns",begin},{"warmup_end_monotonic_ns",warm_end},
        {"measurement_end_monotonic_ns",end},{"callers",profile.callers}}); start.store(true,std::memory_order_release);
    auto sample=[&] {
        Json stages=Json::array();
        for (size_t stage=0;stage<2;++stage) {
            Json types=Json::object();
            for (size_t t=0;t<5;++t) {
                uint64_t attempts=0,committed=0;
                for (size_t n=0;n<profile.callers;++n) { attempts+=counters[n].attempts[stage][t].load(); committed+=counters[n].committed[stage][t].load(); }
                types[c::kind_names[t]]={{"attempts",attempts},{"committed",committed}};
            }
            stages.push_back(types);
        }
        Json row{{"event","mixed-sample"},{"monotonic_ns",Ns()},{"stages",stages},{"process_io",ProcessIO()}};
        if (index_rows) row["index_build_rows"]=index_rows->load(std::memory_order_relaxed);
        if (index_running) row["index_build_running"]=index_running->load(std::memory_order_relaxed);
        Emit(row);
    };
    bool launched=false;
    auto launch=[&] { if (at_measurement && !launched && Ns()>=warm_end) { launched=true; at_measurement(); } };
    launch();
    std::exception_ptr error;
    for (auto& job:jobs) {
        while (job.wait_for(std::chrono::seconds(1))!=std::future_status::ready) { sample(); launch(); }
        try {job.get();} catch (...) {if(!error)error=std::current_exception();}
    }
    if(error)std::rethrow_exception(error);
    sample(); Totals total;
    for(size_t stage=0;stage<2;++stage) {
        uint64_t first=UINT64_MAX,last=0; std::array<Count,5> types;
        for(size_t n=0;n<profile.callers;++n) {
            first=std::min(first,counters[n].first[stage]); last=std::max(last,counters[n].last[stage]);
            for(size_t t=0;t<5;++t)types[t].Merge(counters[n].counts[stage][t]);
        }
        const auto stage_begin=stage?(profile.measure_ns?warm_end:first):(profile.warmup_ns?begin:first);
        const auto seconds=(last-stage_begin)/1e9; Count all; Json by_type=Json::object();
        for(size_t t=0;t<5;++t) {all.Merge(types[t]); by_type[c::kind_names[t]]=types[t].Report(seconds);}
        auto row=all.Report(seconds); row.update({{"event","phase"},{"phase",stage?"mixed-measurement":"mixed-warmup"},
            {"seconds",seconds},{"begin_monotonic_ns",stage_begin},{"end_monotonic_ns",last},{"by_type",by_type}});Emit(row);
        total.orders+=types[0].committed;total.payments+=types[1].committed;total.cents+=types[1].cents;
        total.deliveries+=types[3].committed-types[3].empty;
    }
    Emit({{"event","resources"},{"phase","mixed"},{"before",resources},{"after",db.Resources()}});return total;
}
void Validate(c::Engine& engine,const Profile& profile,const Totals& totals,const char* stage) {
    auto session=engine.Connect(); uint64_t orders=0,warehouse_cents=0,district_cents=0;
    for(uint64_t w=1;w<=profile.shape.warehouses;++w) {
        warehouse_cents+=c::U(session->Get(c::Warehouse,c::Numbers({w}))[1]);
        for(uint64_t d=1;d<=profile.shape.districts;++d) {
            const auto row=session->Get(c::District,c::Numbers({w,d})); const auto next=c::U(row[2]);
            Require(next>=profile.shape.initial_orders+1,"district counter moved backwards");
            orders+=next-profile.shape.initial_orders-1;district_cents+=c::U(row[3]);
        }
    }
    Require(orders==totals.orders && warehouse_cents==totals.cents && district_cents==totals.cents,"committed totals differ from stored rows");
    if(!profile.production) {
        const auto histories=session->All(c::History),customers=session->All(c::Customer),
            stored_orders=session->All(c::Order),queue=session->All(c::NewOrder),lines=session->All(c::OrderLine);
        std::map<std::array<uint64_t,3>,std::array<uint64_t,4>> customers_expected;
        std::map<std::array<uint64_t,3>,std::array<uint64_t,2>> order_amounts;
        std::set<std::array<uint64_t,3>> queued;
        uint64_t history_cents=0,delivered=0;
        for(const auto& row:histories) {
            auto& expected=customers_expected[{c::U(row[1]),c::U(row[2]),c::U(row[3])}];
            expected[0]+=c::U(row[4]);++expected[1];history_cents+=c::U(row[4]);
        }
        Require(histories.size()==totals.payments && history_cents==totals.cents,"payment histories disagree with commits");
        for(const auto& row:queue)queued.insert({c::U(row[0]),c::U(row[1]),c::U(row[2])});
        for(const auto& row:lines) {
            const auto order=c::U(row[2]),line=c::U(row[3]),item=profile.shape.ItemForLine(order,line);
            Require(c::U(row[4])==item && c::U(row[5])==c::Shape::OrderQuantity &&
                c::U(row[6])==c::Shape::Price(item)*c::Shape::OrderQuantity,"order line business values differ");
            Require((c::U(row[7])==0)==(c::U(row[8])==0),"line delivery state inconsistent");
            auto& amount=order_amounts[{c::U(row[0]),c::U(row[1]),order}];amount[0]+=c::U(row[6]);++amount[1];
        }
        const auto initial=profile.shape.warehouses*profile.shape.districts*profile.shape.initial_orders;
        Require(stored_orders.size()==initial+totals.orders && queue.size()==stored_orders.size()-totals.deliveries,"orders/queue cardinality differs from commits");
        for(const auto& row:stored_orders) {
            const std::array<uint64_t,3> key{c::U(row[0]),c::U(row[1]),c::U(row[2])};
            const auto amount=order_amounts.at(key);Require(amount[1]==c::U(row[5]),"order line count mismatch");
            const bool delivered_order=c::U(row[4])!=0;
            Require(queued.count(key)==size_t(!delivered_order),"order and queue delivery states disagree");
            if(delivered_order) {
                ++delivered;auto& expected=customers_expected[{key[0],key[1],c::U(row[3])}];expected[2]+=amount[0];++expected[3];
            }
        }
        Require(delivered==totals.deliveries,"delivery count differs from commits");
        for(const auto& row:customers) {
            const auto expected=customers_expected[{c::U(row[0]),c::U(row[1]),c::U(row[2])}];
            Require(c::U(row[3])==expected[2]-expected[0] && c::U(row[4])==expected[1] && c::U(row[5])==expected[3],
                    "customer balance/payment/delivery counts disagree with histories and orders");
        }
    }
    for(uint64_t n=0;n<profile.validation_keys;++n) {
        const auto w=1+Mix(n)%profile.shape.warehouses,d=1+Mix(n^0xd98219)%profile.shape.districts;
        const auto customer=1+Mix(n^0x529728)%profile.shape.customers,item=1+Mix(n^0x172484)%profile.shape.items;
        c::Outcome outcome; Check(session->Execute({c::Kind::OrderStatus,w,d,customer,0,0},&outcome));
        const auto stock=session->Get(c::Stock,c::Numbers({w,item}));
        const auto reduction=uint64_t((__uint128_t{c::U(stock[4])}*c::Shape::OrderQuantity)%91);
        Require(c::U(stock[3])==c::U(stock[4])*c::Shape::OrderQuantity && c::U(stock[2])==10+(181-reduction)%91,"stock counters disagree");
    }
    Emit({{"event","validation"},{"stage",stage},{"status","PASS"},{"orders",orders},{"payment_cents",warehouse_cents}});
}
void ValidateInitial(c::Engine& engine,const Profile& profile) {
    auto session=engine.Connect();const auto count=profile.production?profile.validation_keys:profile.shape.records;
    for(uint64_t n=0;n<count;++n) {
        const auto ordinal=profile.production?(n<2?n*(profile.shape.records-1):Mix(n)%profile.shape.records):n;
        auto expected=c::Initial(profile.shape,ordinal);
        if(!expected.entries)expected=c::Initial(profile.shape,ordinal-1);
        Require(session->Get(expected.table,c::Primary(expected.table,expected.row))==expected.row,"initial typed row/payload mismatch");
        if(expected.table==c::Order) {
            const auto w=c::U(expected.row[0]),d=c::U(expected.row[1]),customer=c::U(expected.row[3]);
            const auto latest=customer+(profile.shape.initial_orders-customer)/profile.shape.customers*profile.shape.customers;
            c::Outcome outcome;Check(session->Execute({c::Kind::OrderStatus,w,d,customer,0,0},&outcome));
            uint64_t amount=0;for(uint64_t l=1;l<=profile.shape.lines;++l)amount+=c::Shape::Price(profile.shape.ItemForLine(latest,l))*c::Shape::OrderQuantity;
            Require(outcome.order==latest && outcome.amount==amount,"initial automatic order index/line join mismatch");
        }
    }
    Emit({{"event","validation"},{"stage","initial"},{"status","PASS"},{"checks",count}});
}
Json Snapshot(c::Engine& engine) {
    auto session=engine.Connect(); Json result=Json::object();
    for(size_t t=1;t<10;++t) {
        Json rows=Json::array();
        for(const auto& row:session->All(static_cast<c::Table>(t))) {
            Json fields=Json::array();
            for(const auto& value:row)std::visit([&](const auto& field) {
                using T=std::decay_t<decltype(field)>;
                if constexpr(std::is_same_v<T,std::monostate>)fields.push_back(nullptr);
                else fields.push_back(field);
            },value);
            rows.push_back(fields);
        }
        result[c::names[t]]=rows;
    }
    return result;
}
template<class Function> void Timed(const char* phase,Function function) {
    const auto begin=Ns();function();Emit({{"event","maintenance"},{"phase",phase},{"seconds",(Ns()-begin)/1e9}});
}
// Initial order lines per item, from the generator: every warehouse/district
// repeats the same initial orders. Workload operations never delete lines.
std::vector<uint64_t> InitialItemLines(const c::Shape& shape) {
    std::vector<uint64_t> count(shape.items+1);
    for(uint64_t o=1;o<=shape.initial_orders;++o)for(uint64_t l=1;l<=shape.lines;++l)++count.at(shape.ItemForLine(o,l));
    for(auto& n:count)n*=shape.warehouses*shape.districts;
    return count;
}
// Sampled items must match the generated initial lines exactly (and in total
// when no orders were added); the whole index must match the table row count
// unless the plan limits the check to sampled items (full_count false).
void ValidateIndex(c::Engine& engine,const Profile& profile,const std::vector<uint64_t>& initial,const std::string& stage,bool settled) {
    const auto& spec=*profile.index_build; const auto begin=Ns(); uint64_t sampled=0;
    {
        auto session=engine.Connect();
        for(uint64_t n=0;n<profile.index_samples;++n) {
            const auto item=1+Mix(n^0x51ed270b)%profile.shape.items;
            const auto probe=session->ProbeIndex(spec,item,profile.shape.initial_orders);
            Require(probe.initial==initial[item],"index entries for initial order lines differ from generated rows");
            Require(settled?probe.entries==initial[item]:probe.entries>=initial[item],"index entries for a sampled item differ");
            sampled+=probe.entries;
        }
    }
    const auto counted=Ns(); Json result{{"event","validation"},{"stage","index-"+stage},{"status","PASS"},
        {"samples",profile.index_samples},{"sampled_entries",sampled},{"full_count",profile.index_full_count}};
    if(profile.index_full_count) {
        const auto [entries,rows]=engine.CountIndexAndTable(spec);
        Require(entries==rows,"index entry count differs from order_lines rows");
        if(settled)Require(rows==std::accumulate(initial.begin(),initial.end(),uint64_t{0}),"order_lines rows differ from generated rows");
        result["index_entries"]=entries; result["table_rows"]=rows;
    }
    result["probe_seconds"]=(counted-begin)/1e9; result["count_seconds"]=(Ns()-counted)/1e9; Emit(result);
}
// Idle build after load: progress callbacks run on this thread.
void BuildIndexIdle(c::Engine& db,const Profile& profile,const std::vector<uint64_t>& initial) {
    const auto& spec=*profile.index_build; const auto begin=Ns(); auto last=begin;
    db.BuildIndex(spec,[&](uint64_t rows) {
        const auto now=Ns(); if(now-last<5000000000ULL)return; last=now;
        Emit({{"event","progress"},{"phase","index-build-idle"},{"rows",rows},{"seconds",(now-begin)/1e9}});
    });
    const auto seconds=(Ns()-begin)/1e9, rows=double(std::accumulate(initial.begin(),initial.end(),uint64_t{0}));
    Emit({{"event","phase"},{"phase","index-build-idle"},{"index",spec.name},{"columns",spec.columns},{"method",db.IndexBuildMethod()},
        {"seconds",seconds},{"rows",rows},{"rows_s",rows/seconds}});
}
// Online build concurrent with the mixed workload; the build thread never emits.
struct OnlineBuild {
    std::future<void> job; std::atomic<uint64_t> rows{0}; std::atomic<bool> running{false}; uint64_t begin=0,end=0; bool concurrent=false;
    void Launch(c::Engine& db,const c::IndexBuild& spec,bool during_mixed) {
        concurrent=during_mixed; running.store(true);
        job=std::async(std::launch::async,[this,&db,&spec] {
            struct Done {std::atomic<bool>& running;~Done(){running.store(false);}} done{running};
            begin=Ns(); db.BuildIndex(spec,[this](uint64_t n){rows.store(n,std::memory_order_relaxed);}); end=Ns();
        });
    }
    // A build that outlasts the workload reports progress every 5 s, so the
    // external stall watchdog can judge it.
    void Finish(c::Engine& db,const c::IndexBuild& spec) {
        if(!job.valid())Launch(db,spec,false);
        const auto waited=Ns();
        while(job.wait_for(std::chrono::seconds(5))!=std::future_status::ready)
            Emit({{"event","progress"},{"phase","index-build-online"},{"rows",rows.load()},{"seconds",(Ns()-waited)/1e9}});
        job.get();
        Emit({{"event","phase"},{"phase","index-build-online"},{"index",spec.name},{"columns",spec.columns},{"method",db.IndexBuildMethod()},
            {"concurrent_with_mixed",concurrent},{"begin_monotonic_ns",begin},{"end_monotonic_ns",end},
            {"seconds",(end-begin)/1e9},{"progress_rows",rows.load()}});
    }
};
} // namespace

int main(int argc,char** argv) {
    struct Redirect {std::streambuf* original=std::cout.rdbuf(std::cerr.rdbuf());~Redirect(){std::cout.rdbuf(original);}} redirect;
    try {
        Require(argc>=3 && argc<=5,"usage: order_comparison PLAN ENGINE [--check-config | --verify TOTALS.json]");
        const Profile profile(argv[1]);const std::string engine=argv[2];
        c::PlannedIndex()=profile.index_build;
        const bool foreign_keys=profile.plan.value("foreign_keys",false);
        const bool extra_indexes=profile.plan.value("extra_indexes",false);
        Require(engine=="axiom" || engine=="postgresql" || engine=="legacy"
#ifdef AXIOM_RELATIONAL_MYROCKS
            || engine=="myrocks" || engine=="innodb"
#endif
#ifdef AXIOM_RELATIONAL_SQLITE
            || engine=="sqlite"
#endif
            ,"unknown comparison engine");
        Require(engine!="legacy" || !profile.production,"retained baseline replaces representative legacy rerun");
        Require(!foreign_keys || engine!="myrocks","MyRocks is not an enforced-FK comparator");
        Require(!extra_indexes || ((engine=="axiom" || engine=="myrocks") && !foreign_keys),
            "Index-only mode requires Axiom or MyRocks with foreign_keys=false");
        if(profile.production)Require(profile.plan.at("engine")==engine,"plan/engine mismatch");
        if(engine=="innodb")Require(profile.plan.at("load_buffer_bytes")==ReadJson(profile.plan.at("engine_profile")).at("engines").at("rocksdb").at("write_buffer_bytes"),
            "InnoDB load envelope must preserve the recorded MariaDB transaction budget");
#ifdef AXIOM_RELATIONAL_SQLITE
        Json sqlite_profile;
        if(engine=="sqlite") {
            Require(foreign_keys && !extra_indexes,"SQLite arm requires all four indexes and native foreign keys");
            sqlite_profile=ReadJson(profile.plan.at("sqlite_profile"));
            Require((sqlite_profile.at("profile")=="sqlite-native-v1" || sqlite_profile.at("profile")=="sqlite-restart-v1") &&
                sqlite_profile.at("version")==sqlite3_libversion() &&
                sqlite_profile.at("pragmas").at("journal_mode")=="wal" &&
                sqlite_profile.at("pragmas").at("synchronous")==2 &&
                sqlite_profile.at("pragmas").at("foreign_keys")==1 &&
                sqlite_profile.at("pragmas").at("read_uncommitted")==0,"SQLite profile/durability/FK drift");
            if(sqlite_profile.at("profile")=="sqlite-restart-v1")Require(
                sqlite_profile.at("checkpoint_mode")=="restart" && sqlite_profile.at("checkpoint_pages")==1000 &&
                sqlite_profile.at("pragmas").at("wal_autocheckpoint")==0,
                "SQLite RESTART policy must preserve the original 1000-page threshold");
            Emit({{"event","sqlite-config"},{"profile",sqlite_profile},{"source_id",sqlite3_sourceid()},
                {"path",profile.plan.at("sqlite_path")},{"schema_layout","STRICT; composite PK WITHOUT ROWID; single INTEGER PK rowid"}});
        }
#endif
        Emit({{"event","config"},{"engine",engine},{"profile",profile.plan.at("profile")},{"shape",profile.plan.at("shape")},
            {"sustained_measurement",profile.plan.contains("sustained_measurement_seconds")},
            {"mixed_profile",profile.mixed},{"axiom_effective",SemanticEngine::Configuration(profile.settings)},
            {"memory_allowance",profile.plan.value("memory_allowance",std::string("fixture"))},
            {"memory_max_bytes",profile.plan.value("memory_max_bytes",uint64_t{0})},
            {"records",c::InitialEntries(profile.shape,foreign_keys || extra_indexes)},{"base_rows",c::InitialEntries(profile.shape,false)-c::InitialCounts(profile.shape)[c::Order]},
            {"extra_indexes",extra_indexes},
            {"secondary_indexes",c::IndexCatalogRows(foreign_keys || extra_indexes).size()},
            {"foreign_keys",foreign_keys && engine!="legacy"},{"fk_constraints",foreign_keys && engine!="legacy"?9:0},
            {"fixture_oracle_only",engine=="legacy"},{"automatic_indexes",true},{"tpc_c_compliant",false}});
        if(argc==4){Require(std::string(argv[3])=="--check-config","unknown argument");return 0;}
        if(argc==5)Require(std::string(argv[3])=="--verify","unknown verification argument");
        auto open=[&](bool fresh)->std::unique_ptr<c::Engine> {
            if(engine=="axiom" || engine=="legacy") {
                auto settings=profile.settings;if(!fresh)SemanticEngine::RequireExisting(settings);
                SemanticEngine::CheckStorage(settings,fresh);
                if(engine=="legacy") {
                    auto result=std::make_unique<c::LegacyEngine>(profile.plan.at("axiom_path"),settings,profile.shape);
                    result->threshold=profile.threshold;return result;
                }
                const auto envelope=ReadJson(profile.plan.at("engine_profile")).at("engines").at("axiom").at("wal_max_bytes").get<uint64_t>();
                return std::make_unique<c::AxiomEngine>(profile.plan.at("axiom_path"),settings,profile.shape,profile.threshold,envelope,fresh,foreign_keys,extra_indexes);
            }
#ifdef AXIOM_RELATIONAL_MYROCKS
            if(engine=="myrocks" || engine=="innodb")return std::make_unique<c::MyRocksEngine>(profile.plan.at("myrocks_socket"),profile.shape,
                profile.threshold,profile.plan.at("myrocks_schema"),fresh,engine=="innodb",profile.plan.value("load_buffer_bytes",uint64_t{0}),foreign_keys,extra_indexes);
#endif
#ifdef AXIOM_RELATIONAL_SQLITE
            if(engine=="sqlite")return std::make_unique<c::SQLiteEngine>(profile.plan.at("sqlite_path"),profile.shape,
                profile.threshold,sqlite_profile,fresh);
#endif
            return std::make_unique<c::PostgresEngine>(profile.plan.at("postgres_connection"),profile.shape,
                profile.threshold,profile.plan.at("postgres_schema"),fresh,foreign_keys);
        };
        if(argc==5) {
            const auto recorded=ReadJson(argv[4]); Totals expected{recorded.at("orders"),recorded.at("payments"),
                recorded.at("payment_cents"),recorded.at("deliveries")};
            auto restored=open(false);Validate(*restored,profile,expected,"server-restarted");
            if(!profile.production)Emit({{"event","fixture-state"},{"stage","server-restarted"},{"tables",Snapshot(*restored)}});
            restored->Close();Emit({{"event","complete"},{"status","PASS"}});return 0;
        }
        std::unique_ptr<c::Engine> db;Timed("open",[&]{db=open(true);});db->Load(profile.loaders);
        Timed("load-flush",[&]{db->Flush();});ValidateInitial(*db,profile); Totals totals;
        std::vector<uint64_t> item_lines; OnlineBuild online;
        auto launch_online=[&]{online.Launch(*db,*profile.index_build,true);};
        if(profile.index_build) {
            item_lines=InitialItemLines(profile.shape);
            BuildIndexIdle(*db,profile,item_lines); ValidateIndex(*db,profile,item_lines,"idle",true);
            Timed("index-drop",[&]{db->DropIndex(*profile.index_build);});
        }
        if(!profile.production) {
            Emit({{"event","fixture-state"},{"stage","initial"},{"tables",Snapshot(*db)}});
            auto session=db->Connect();Json outcomes=Json::array();
            for(uint64_t n=0;n<profile.queries;++n) {
                const auto request=profile.Request(n); c::Outcome outcome;const bool commit=n%13!=0;
                Check(session->Execute(request,&outcome,commit));if(commit)Add(&totals,request,outcome);
                outcomes.push_back({{"ordinal",n},{"kind",c::kind_names[static_cast<size_t>(request.kind)]},
                    {"commit",commit},{"order",outcome.order},{"amount",outcome.amount}});
            }
            session.reset();Emit({{"event","fixture-outcomes"},{"operations",outcomes}});
            Emit({{"event","fixture-state"},{"stage","updated"},{"tables",Snapshot(*db)}});
        } else if(profile.index_build) {
            totals=Mixed(*db,profile,0,launch_online,&online.rows,&online.running);
            online.Finish(*db,*profile.index_build); ValidateIndex(*db,profile,item_lines,"online",false);
        } else totals=Mixed(*db,profile);
        Validate(*db,profile,totals,"updated");Timed("close",[&]{db->Close();db.reset();});
        Timed("reopen",[&]{db=open(false);});Validate(*db,profile,totals,"reopened");
        if(profile.index_build && profile.production)ValidateIndex(*db,profile,item_lines,"reopened",false);
        if(!profile.production)Emit({{"event","fixture-state"},{"stage","reopened"},{"tables",Snapshot(*db)}});
        if(!profile.production) {
            const auto concurrent=profile.index_build?Mixed(*db,profile,profile.queries,launch_online,&online.rows,&online.running):Mixed(*db,profile,profile.queries);
            if(profile.index_build){online.Finish(*db,*profile.index_build);ValidateIndex(*db,profile,item_lines,"online",false);}
            totals.orders+=concurrent.orders;totals.payments+=concurrent.payments;totals.cents+=concurrent.cents;totals.deliveries+=concurrent.deliveries;
            Validate(*db,profile,totals,"concurrent");Timed("concurrent-close",[&]{db->Close();db.reset();});
            Timed("concurrent-reopen",[&]{db=open(false);});Validate(*db,profile,totals,"concurrent-reopened");
        }
        Emit({{"event","resources"},{"phase","final"},{"resources",db->Resources()}});
        Timed("final-close",[&]{db->Close();db.reset();});
        struct rusage usage{};Require(getrusage(RUSAGE_SELF,&usage)==0,"RSS unavailable");
        Emit({{"event","complete"},{"status","PASS"},{"orders",totals.orders},{"payments",totals.payments},
            {"payment_cents",totals.cents},{"deliveries",totals.deliveries},{"peak_client_rss_kib",usage.ru_maxrss}});return 0;
    }catch(const std::exception& error){Emit({{"event","failure"},{"message",error.what()}});return 1;}
}
