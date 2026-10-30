// Shared sustained generator; operation definitions are identical to the
// single-phase diagnostic. Warm-up and measurement keep the same caller threads.
#define main RelationalSinglePhaseMain
#include "relational.cpp"
#undef main
#include <cstring>
#include <limits>

namespace {
constexpr std::array<Kind, 5> kinds{{Kind::NewOrder, Kind::Payment, Kind::OrderStatus,
                                   Kind::Delivery, Kind::StockLevel}};
struct MixedProfile {
    Json json;
    uint64_t warmup_ns = 0, measurement_ns = 0, sample_ns = 0, seed = 0, total_weight = 0;
    std::array<uint64_t, kinds.size()> cumulative{};
    explicit MixedProfile(const std::string& path) {
        std::ifstream input(path); Require(bool(input), "mixed profile required"); input >> json;
        Require(json.at("profile") == "relational-mixed-v1", "unknown mixed profile");
        const auto warm = json.at("warmup_seconds").get<uint64_t>();
        const auto measure = json.at("measurement_seconds").get<uint64_t>();
        const auto sample = json.at("sample_seconds").get<uint64_t>();
        Require(sample && warm <= UINT64_MAX / 1000000000ULL &&
                    measure <= UINT64_MAX / 1000000000ULL - warm &&
                    sample <= UINT64_MAX / 1000000000ULL, "mixed duration overflow");
        warmup_ns = warm * 1000000000ULL; measurement_ns = measure * 1000000000ULL;
        sample_ns = sample * 1000000000ULL; seed = json.at("seed").get<uint64_t>();
        Require(json.at("weights").size() == kinds.size(), "mixed transaction weights incomplete");
        for (size_t i = 0; i < kinds.size(); ++i) {
            const auto weight = json.at("weights").at(Name(kinds[i])).get<uint64_t>();
            Require(weight && weight <= UINT64_MAX - total_weight, "mixed weight invalid");
            total_weight += weight; cumulative[i] = total_weight;
        }
    }
    size_t Callers(size_t load_callers) const {
        if (!json.contains("transaction_callers")) return load_callers;
        const auto& declared = json.at("transaction_callers");
        Require(declared.is_number_unsigned() ||
                    (declared.is_number_integer() && declared.get<int64_t>() > 0),
                "transaction caller count must be a positive integer");
        const auto value = declared.get<uint64_t>();
        Require(value && value <= std::numeric_limits<size_t>::max(),
                "transaction caller count is out of range");
        return static_cast<size_t>(value);
    }
    size_t Select(uint64_t ordinal) const {
        const auto ticket = Mix(ordinal ^ seed) % total_weight;
        return std::upper_bound(cumulative.begin(), cumulative.end(), ticket) - cumulative.begin();
    }
};
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
Json ReadStageReport(const axiom::read_stage_timing::Result& result) {
    using namespace axiom::read_stage_timing;
    Json groups = Json::object(); uint64_t wall = 0, cpu = 0;
    for (size_t g = 0; g < kGroups; ++g) {
        Json stages = Json::object(); uint64_t group_wall = 0, group_cpu = 0;
        for (size_t s = 0; s < kStages; ++s) {
            const auto& cell = result.cells[g][s];
            group_wall += cell.wall_ns; group_cpu += cell.cpu_ns;
            if (cell.entries || cell.wall_ns)
                stages[stage_names[s]] = {{"wall_ns", cell.wall_ns}, {"cpu_ns", cell.cpu_ns}, {"entries", cell.entries}};
        }
        wall += group_wall; cpu += group_cpu;
        groups[group_names[g]] = {{"wall_ns", group_wall}, {"cpu_ns", group_cpu}, {"stages", stages},
            {"native_batch_waves", result.native_batch_waves[g]}, {"native_batch_requests", result.native_batch_requests[g]},
            {"native_batch_bytes", result.native_batch_bytes[g]}, {"fallback_batch_requests", result.fallback_batch_requests[g]},
            {"scan_calls", result.scan_calls[g]}, {"scan_single_row_calls", result.scan_single_row_calls[g]}, {"scan_runs", result.scan_runs[g]}};
    }
    Require(wall == result.wall_ns && cpu == result.cpu_ns, "read-stage accounting does not partition elapsed time");
    return {{"attempts", result.attempts}, {"wall_ns", wall}, {"cpu_ns", cpu},
            {"transitions", result.transitions}, {"exclusive", true}, {"groups", groups}};
}
#endif
struct MixedCount {
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
    axiom::read_stage_timing::Result read_stages;
#endif
    uint64_t attempts = 0, committed = 0, conflicts = 0, empty_deliveries = 0, cents = 0;
    uint64_t reads = 0, writes = 0, scans = 0;
    Latency latency, committed_latency;
    void Merge(const MixedCount& c) {
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
        read_stages.Merge(c.read_stages);
#endif
        attempts += c.attempts; committed += c.committed; conflicts += c.conflicts;
        empty_deliveries += c.empty_deliveries; cents += c.cents;
        reads += c.reads; writes += c.writes; scans += c.scans;
        latency.Merge(c.latency); committed_latency.Merge(c.committed_latency);
    }
    Json Report(double seconds) const {
        Json report{{"attempts", attempts}, {"committed", committed}, {"conflicts", conflicts},
            {"attempts_s", attempts / seconds}, {"committed_s", committed / seconds},
            {"empty_deliveries", empty_deliveries}, {"payment_cents", cents},
            {"record_reads", reads}, {"record_writes_attempted", writes}, {"records_scanned", scans},
            {"latency_attempts", latency.Report()}, {"latency_committed", committed_latency.Report()}};
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
        if (read_stages.attempts) report["read_stages"] = ReadStageReport(read_stages);
#endif
        return report;
    }
};
struct alignas(64) MixedCaller {
    std::array<std::array<MixedCount, kinds.size()>, 2> count;
    std::array<std::array<std::atomic<uint64_t>, kinds.size()>, 2> attempts{}, committed{};
    std::array<std::array<std::atomic<uint64_t>, kinds.size()>, 2> latency_ns{};
    std::array<uint64_t, 2> first_ns{}, last_ns{};
    MixedCaller() {
        for (size_t stage = 0; stage < count.size(); ++stage)
            for (size_t type = 0; type < kinds.size(); ++type) {
                attempts[stage][type].store(0); committed[stage][type].store(0);
                latency_ns[stage][type].store(0);
            }
    }
};

void MixedAttempt(SemanticEngine& db, const Options& options, Kind kind,
                  uint64_t ordinal, MixedCount& count) {
    const auto& shape = options.shape;
    const auto warehouse = 1 + Mix(ordinal) % shape.warehouses;
    const auto district = 1 + Mix(ordinal ^ 0xaed2b19f) % shape.districts;
    const auto customer = 1 + Mix(ordinal ^ 0xf129d348) % shape.customers;
    const uint64_t payment = 1 + Mix(ordinal ^ 0x49271ac5) % 500000;
    uint64_t order = 0, amount = 0;
    const auto begin = Ns();
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
    axiom::read_stage_timing::Recorder stage_recorder(kind == Kind::StockLevel);
#endif
    auto transaction = db.BeginTransaction();
    rel::Operations operations(*transaction, shape); axiom::Status status;
    switch (kind) {
        case Kind::NewOrder: status = operations.NewOrderTxn(warehouse, district, customer, &order); break;
        case Kind::Payment:
            Require(ordinal != UINT64_MAX, "payment history sequence exhausted");
            status = operations.PaymentTxn(warehouse, district, customer, payment, ordinal + 1); break;
        case Kind::OrderStatus: status = operations.OrderStatusTxn(warehouse, district, customer, &order, &amount); break;
        case Kind::Delivery: status = operations.DeliveryTxn(warehouse, district, ordinal + 1, &order, &amount); break;
        case Kind::StockLevel: status = operations.StockLevelTxn(warehouse, district, options.stock_threshold, &amount); break;
    }
    {
    AXIOM_READ_STAGE_SCOPE(finish_stage, TransactionFinish);
    if (status.ok()) status = transaction->Commit();
    if (!status.ok()) Check(transaction->Rollback());
    transaction.reset();
    }
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
    stage_recorder.Stop(); count.read_stages.Merge(stage_recorder.result());
#endif
    const auto duration = Ns() - begin;
    ++count.attempts; count.latency.Add(duration);
    count.reads += operations.read_records; count.writes += operations.written_records; count.scans += operations.scanned_records;
    if (status.ok()) {
        ++count.committed; count.committed_latency.Add(duration);
        if (kind == Kind::Payment) count.cents += payment;
        if (kind == Kind::Delivery && !order) ++count.empty_deliveries;
    } else if (Conflict(status)) ++count.conflicts;
    else Check(status);
}

Totals MixedRun(SemanticEngine& db, const Options& options, const MixedProfile& profile,
                uint64_t ordinal_base = 0) {
    const auto callers = profile.Callers(options.writers);
    Require(ordinal_base <= UINT64_MAX - callers, "mixed query sequence exhausted");
    auto counters = std::make_unique<MixedCaller[]>(callers);
    std::atomic<bool> start{false}, cancel{false}; std::atomic<size_t> ready{0};
    uint64_t begin = 0, warmup_end = 0, end = 0;
    std::vector<std::future<void>> jobs;
    struct Release { std::atomic<bool>& flag; ~Release() { flag.store(true, std::memory_order_release); } } release{start};
    for (size_t caller = 0; caller < callers; ++caller) {
        jobs.push_back(std::async(std::launch::async, [&, caller] {
            ready.fetch_add(1); while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            try {
                uint64_t ordinal = ordinal_base + caller;
                for (size_t stage = 0; stage < 2 && !cancel.load(); ++stage) {
                    auto& c = counters[caller]; c.first_ns[stage] = Ns();
                    const auto deadline = stage ? end : warmup_end;
                    uint64_t stage_ordinal = caller;
                    while (!cancel.load(std::memory_order_relaxed) &&
                           (stage_ordinal < options.queries || Ns() < deadline)) {
                        const auto type = profile.Select(ordinal);
                        MixedAttempt(db, options, kinds[type], ordinal, c.count[stage][type]);
                        // Caller-local publication; no shared per-operation counter.
                        c.attempts[stage][type].store(c.count[stage][type].attempts, std::memory_order_relaxed);
                        c.committed[stage][type].store(c.count[stage][type].committed, std::memory_order_relaxed);
                        c.latency_ns[stage][type].store(static_cast<uint64_t>(c.count[stage][type].latency.total),
                                                      std::memory_order_relaxed);
                        Require(ordinal <= UINT64_MAX - callers && stage_ordinal <= UINT64_MAX - callers,
                                "mixed query sequence exhausted");
                        ordinal += callers; stage_ordinal += callers;
                    }
                    c.last_ns[stage] = Ns();
                }
            } catch (...) { cancel.store(true); throw; }
        }));
    }
    while (ready.load() != callers) std::this_thread::yield();
    const auto before = db.Resources(); begin = Ns();
    Require(profile.warmup_ns + profile.measurement_ns <= UINT64_MAX - begin, "mixed deadline overflow");
    warmup_end = begin + profile.warmup_ns; end = warmup_end + profile.measurement_ns;
    Emit({{"event", "mixed-begin"}, {"begin_monotonic_ns", begin},
        {"warmup_end_monotonic_ns", warmup_end}, {"measurement_end_monotonic_ns", end},
        {"callers", callers}, {"read_service", db.ReadService()}, {"process_io", ProcessIO()}});
    start.store(true, std::memory_order_release);
    auto sample = [&] {
            Json by_stage = Json::array();
            for (size_t stage = 0; stage < 2; ++stage) {
                Json types = Json::object();
                for (size_t type = 0; type < kinds.size(); ++type) {
                    uint64_t attempts = 0, committed = 0, latency_ns = 0;
                    for (size_t c = 0; c < callers; ++c) {
                        attempts += counters[c].attempts[stage][type].load(std::memory_order_relaxed);
                        committed += counters[c].committed[stage][type].load(std::memory_order_relaxed);
                        latency_ns += counters[c].latency_ns[stage][type].load(std::memory_order_relaxed);
                    }
                    types[Name(kinds[type])] = {{"attempts", attempts}, {"committed", committed},
                                              {"latency_ns", latency_ns}};
                }
                by_stage.push_back(types);
            }
            Json row{{"event", "mixed-sample"}, {"monotonic_ns", Ns()}, {"stages", by_stage},
                {"read_service", db.ReadService()}};
            row.update(ProcessIO()); Emit(row);
    };
    std::exception_ptr error;
    for (auto& job : jobs) {
        while (job.wait_for(std::chrono::nanoseconds(profile.sample_ns)) != std::future_status::ready) sample();
        try { job.get(); } catch (...) { if (!error) error = std::current_exception(); }
    }
    if (error) std::rethrow_exception(error);
    sample(); // Preserve the final partial sampling interval as well.
    Totals totals;
    for (size_t stage = 0; stage < 2; ++stage) {
        uint64_t first = UINT64_MAX, last = 0; MixedCount all;
        std::array<MixedCount, kinds.size()> by_type{}; Json caller_attempts = Json::array();
        for (size_t c = 0; c < callers; ++c) {
            first = std::min(first, counters[c].first_ns[stage]); last = std::max(last, counters[c].last_ns[stage]);
            uint64_t calls = 0;
            for (size_t type = 0; type < kinds.size(); ++type) {
                by_type[type].Merge(counters[c].count[stage][type]); calls += counters[c].count[stage][type].attempts;
            }
            caller_attempts.push_back(calls);
        }
        const auto stage_begin = stage ? (profile.measurement_ns ? warmup_end : first)
                                       : (profile.warmup_ns ? begin : first);
        const double seconds = (last - stage_begin) / 1e9; Require(seconds > 0, "empty mixed stage");
        Json types = Json::object();
        for (size_t type = 0; type < kinds.size(); ++type) {
            all.Merge(by_type[type]); types[Name(kinds[type])] = by_type[type].Report(seconds);
        }
        totals.new_orders += by_type[0].committed; totals.payments += by_type[1].committed;
        totals.payment_cents += by_type[1].cents;
        totals.deliveries += by_type[3].committed - by_type[3].empty_deliveries;
        Json row = all.Report(seconds); row.update({{"event", "phase"}, {"phase", stage ? "mixed-measurement" : "mixed-warmup"},
            {"measurement", "aggregate-closed-loop"}, {"seconds", seconds}, {"begin_monotonic_ns", stage_begin},
            {"end_monotonic_ns", last}, {"by_type", types}, {"callers", callers}, {"caller_attempts", caller_attempts}});
        // Phase timing/outcomes are separate from the final I/O observation;
        // the timestamped samples carry the continuous physical-I/O timeline.
        Emit(row);
    }
    Emit({{"event", "resources"}, {"phase", "mixed"}, {"before", before}, {"after", db.Resources()}});
    return totals;
}
} // namespace

namespace {
void ValidateHistory(SemanticEngine& db, const Options& options, const Totals& totals) {
    if (options.profile != "correctness-fixture") return;
    // A complete empty tuple ends before any history ID. Scan the table prefix
    // instead, so this check actually visits every committed payment row.
    const auto prefix = rel::Prefix(rel::History, {});
    auto cursor = db.NewIterator(); cursor->Seek(prefix);
    uint64_t count = 0, cents = 0;
    for (; cursor->Valid(); cursor->Next()) {
        const auto key = cursor->key();
        if (key.size() < prefix.size() || std::memcmp(key.data(), prefix.data(), prefix.size())) break;
        const auto bytes = cursor->value();
        const auto row = rel::Decode(std::vector<uint8_t>(bytes.data(), bytes.data() + bytes.size()));
        Require(row.size() == 4, "invalid payment history row"); ++count; cents += row[3];
    }
    Check(cursor->status());
    Require(count == totals.payments, "payment history count differs from committed payments");
    Require(cents == totals.payment_cents, "payment history amount differs from committed payments");
    Emit({{"event", "history-check"}, {"status", "PASS"}, {"histories", count}, {"payment_cents", cents}});
}
} // namespace

#ifndef AXIOM_RELATIONAL_MIXED_LIBRARY_ONLY
int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        std::string mixed_path;
        bool durable = false, durability_seen = false;
        std::vector<char*> ordinary{argv[0]};
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "missing mixed option value");
            if (std::string(argv[i]) == "--mixed-profile") { Require(mixed_path.empty(), "duplicate mixed profile"); mixed_path = argv[i + 1]; }
            else if (std::string(argv[i]) == "--durability") {
                Require(!durability_seen, "duplicate durability option"); durability_seen = true;
                const std::string value = argv[i + 1];
                Require(value == "off" || value == "sync", "durability must be off or sync");
                durable = value == "sync";
            }
            else { ordinary.push_back(argv[i]); ordinary.push_back(argv[i + 1]); }
        }
        const MixedProfile mixed(mixed_path);
        const auto options = Parse(static_cast<int>(ordinary.size()), ordinary.data(), true);
        Require(mixed.measurement_ns / 1000000000ULL == options.seconds, "mixed measurement duration differs from arguments"); const auto& shape = options.shape;
        const bool production = options.profile == "validated-production-v1";
#ifdef AXIOM_WORKLOAD_ROCKSDB
        const char* engine = "rocksdb";
#else
        const char* engine = "axiom";
#endif
        Json expected; uint64_t raw_capacity = 0;
        if (production) {
            std::ifstream input(options.profile_lock); Require(bool(input), "cannot read recorded production profile");
            Json profile; input >> profile; Require(profile.at("profile") == options.profile, "production profile mismatch");
            expected = profile.at("engines").at(engine);
            raw_capacity = profile.at("raw_capacity_bytes").get<uint64_t>();
        }
        auto settings = SemanticEngine::BuildSettings(options.path, expected, production, raw_capacity, durable);
        const auto actual = SemanticEngine::Configuration(settings);
        if (production && actual != expected)
            throw std::runtime_error("production configuration drift: " + Json::diff(expected, actual).dump());
        const auto index_records = shape.warehouses * shape.districts * shape.initial_orders;
        Json config{{"event", "config"}, {"driver", "relational-mixed-v1"}, {"profile", options.profile},
            {"engine_config", actual}, {"public_api", true}, {"records", shape.records},
            {"table_rows", shape.records - index_records}, {"secondary_index_entries", index_records},
            {"target_records", options.target_records}, {"warehouses", shape.warehouses}, {"districts", shape.districts},
            {"customers", shape.customers}, {"items", shape.items}, {"initial_orders", shape.initial_orders}, {"lines", shape.lines},
            {"stock_window", shape.stock_window}, {"stock_threshold", options.stock_threshold}, {"value_bytes", shape.value_bytes},
            {"writers", options.writers}, {"read_callers", options.readers}, {"phase_seconds", options.seconds},
            {"queries", options.queries}, {"validation_keys", options.validation_keys},
            {"isolation", "snapshot-with-tracked-point-write-conflicts"}, {"workload", "continuous-mixed-transactions"},
            {"tpc_c_compliant", false}, {"point_read_execution", rel::kPointReadExecution}};
        config["mixed_profile"] = mixed.json; config["transaction_callers"] = mixed.Callers(options.writers);
        config["storage_namespace"] = production && std::string(engine) == "axiom"
            ? std::filesystem::path(options.path).filename().string() : "";
        config.update(actual); Emit(config); if (options.check_config) return 0;
        Require(!std::filesystem::exists(options.path), "new workload path must not exist");
        SemanticEngine::CheckStorage(settings, true);
        std::unique_ptr<SemanticEngine> db;
        Timed("open", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        const auto load = ConcurrentLoadPhase("load", options.writers, shape.records, [&](size_t) {
            return [&](uint64_t ordinal, Latency& latency) {
                const auto [key, value] = shape.Initial(ordinal);
                const auto begin = Ns(); const auto status = db->Put(key, value); latency.Add(Ns() - begin); Check(status);
                return uint64_t{1};
            };
        }, NoLoadFinish{}, LoadClaimLimit(actual, options.writers,
            shape.value_bytes + shape.Initial(shape.records - 1).first.size()));
        Json load_row{{"event", "phase"}, {"phase", "load"}, {"records", load.keys}, {"seconds", load.seconds},
            {"calls", load.latency.count}, {"calls_s", load.latency.count / load.seconds}, {"latency", load.latency.Report()},
            {"callers", options.writers}, {"caller_calls", load.caller_calls}, {"measurement", "aggregate-closed-loop"}};
        load_row.update(ProcessIO()); Emit(load_row);
        Timed("load-flush", [&] { db->Flush(); }); ValidateInitial(*db, options);
        const auto totals = MixedRun(*db, options, mixed);
        ValidateUpdated(*db, options, totals, "updated"); ValidateHistory(*db, options, totals);
        Timed("close", [&] { db->Close(); db.reset(); });
        SemanticEngine::RequireExisting(settings);
        Timed("reopen", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        ValidateUpdated(*db, options, totals, "reopened");
        Timed("final-close", [&] { db->Close(); db.reset(); });
        struct rusage usage{}; Require(getrusage(RUSAGE_SELF, &usage) == 0, "RSS unavailable");
        Emit({{"event", "complete"}, {"status", "PASS"}, {"new_orders", totals.new_orders}, {"payments", totals.payments},
              {"payment_cents", totals.payment_cents}, {"delivered_orders", totals.deliveries}, {"peak_rss_kib", usage.ru_maxrss}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
#endif
