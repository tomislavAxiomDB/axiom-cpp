#include "semantic_engine.h"
#include "concurrent_read_phase.h"
#include "relational_operations.h"
#include <charconv>

namespace {
namespace rel = relational_workload;
struct Options {
    rel::Shape shape{};
    std::string path, profile, profile_lock;
    uint64_t target_records = 0, queries = 0, seconds = 0, validation_keys = 0, stock_threshold = 0;
    size_t writers = 0, readers = 0;
    bool check_config = false;
};
uint64_t Number(const std::string& text) {
    uint64_t value = 0; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    Require(!text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "unsigned integer required");
    return value;
}
Options Parse(int argc, char** argv, bool mixed_workload = false) {
    Options options;
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "missing option value"); const std::string name = argv[i], text = argv[i + 1];
        if (name == "--db") { options.path = text; continue; }
        if (name == "--profile") { options.profile = text; continue; }
        if (name == "--profile-lock") { options.profile_lock = text; continue; }
        const auto value = Number(text);
        if (name == "--warehouses") options.shape.warehouses = value;
        else if (name == "--districts") options.shape.districts = value;
        else if (name == "--customers") options.shape.customers = value;
        else if (name == "--items") options.shape.items = value;
        else if (name == "--orders") options.shape.initial_orders = value;
        else if (name == "--lines") options.shape.lines = value;
        else if (name == "--stock-window") options.shape.stock_window = value;
        else if (name == "--stock-threshold") options.stock_threshold = value;
        else if (name == "--value-bytes") options.shape.value_bytes = value;
        else if (name == "--target-records") options.target_records = value;
        else if (name == "--queries") options.queries = value;
        else if (name == "--seconds") options.seconds = value;
        else if (name == "--writers") options.writers = value;
        else if (name == "--readers") options.readers = value;
        else if (name == "--validation-keys") options.validation_keys = value;
        else if (name == "--check-config") { Require(value <= 1, "invalid check-config"); options.check_config = value; }
        else throw std::invalid_argument("unknown relational option: " + name);
    }
    if (options.target_records) {
        Require(!options.shape.warehouses, "choose warehouses or target-records, not both");
        options.shape.warehouses = 1; options.shape.Validate();
        Require(options.target_records >= options.shape.records, "record target cannot hold one warehouse");
        options.shape.warehouses = (options.target_records - options.shape.items) / options.shape.per_warehouse;
    }
    options.shape.Validate();
    Require(!options.path.empty() && options.shape.records <= 1000000000 && options.queries &&
            options.writers && options.writers <= 16 && options.readers && options.readers <= 96 &&
            options.validation_keys <= options.shape.records && options.shape.value_bytes <= 16384 && options.stock_threshold,
            "invalid relational dimensions");
    Require(options.profile == "correctness-fixture" || options.profile == "validated-production-v1", "explicit profile required");
    if (options.profile == "correctness-fixture")
        Require(options.shape.records <= 100003 && options.seconds == 0, "fixture resources cannot run representative workload");
    else Require(!options.profile_lock.empty() && options.writers == 16 && options.readers == 96 &&
                 (mixed_workload ? options.seconds > 0 : options.seconds == 60) && options.validation_keys,
                 "representative workload requires established profile/callers/duration");
    return options;
}
uint64_t Mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL; return x ^ (x >> 31);
}
template<class Function> void Timed(const std::string& phase, Function function) {
    const auto begin = Ns(); function(); Json row{{"event", "maintenance"}, {"phase", phase}, {"seconds", (Ns() - begin) / 1e9}};
    row.update(ProcessIO()); Emit(row);
}
bool Conflict(const axiom::Status& status) {
    return status.IsBusy() || status.IsTimedOut() || status.code() == axiom::Status::Code::kAborted;
}
enum class Kind { NewOrder, Payment, OrderStatus, Delivery, StockLevel };
const char* Name(Kind kind) {
    switch (kind) {
        case Kind::NewOrder: return "new-order"; case Kind::Payment: return "payment";
        case Kind::OrderStatus: return "order-status"; case Kind::Delivery: return "delivery";
        case Kind::StockLevel: return "stock-level";
    }
    throw std::logic_error("unknown transaction kind");
}
struct Totals { uint64_t new_orders = 0, payments = 0, payment_cents = 0, deliveries = 0; };
void ValidateInitial(SemanticEngine& db, const Options& options) {
    const auto begin = Ns(), count = options.validation_keys ? options.validation_keys : options.shape.records;
    std::vector<uint8_t> value;
    for (uint64_t i = 0; i < count; ++i) {
        const auto ordinal = count == options.shape.records ? i : i < 2 ? i * (options.shape.records - 1) : Mix(i) % options.shape.records;
        const auto [key, expected] = options.shape.Initial(ordinal); Check(db.Get(key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "initial relational table/index value mismatch");
    }
    uint64_t scanned = 0;
    if (count == options.shape.records) {
        auto cursor = db.NewIterator(); cursor->SeekToFirst();
        for (; cursor->Valid(); cursor->Next()) ++scanned;
        Check(cursor->status()); Require(scanned == options.shape.records, "initial relational key count mismatch");
    }
    Emit({{"event", "validation"}, {"stage", "loaded"}, {"mode", count == options.shape.records ? "exhaustive" : "sampled"},
        {"point_checks", count}, {"scanned_records", scanned}, {"seconds", (Ns() - begin) / 1e9}, {"status", "PASS"}});
}
rel::Row GetRow(SemanticEngine::Transaction& transaction, const std::string& key, size_t fields) {
    std::vector<uint8_t> bytes; Check(transaction.Get(key, &bytes)); auto row = rel::Decode(bytes);
    Require(row.size() == fields, "relational validation field count mismatch"); return row;
}
void ValidateUpdated(SemanticEngine& db, const Options& options, const Totals& totals, const char* stage) {
    const auto begin = Ns(); const auto& shape = options.shape;
    uint64_t allocated_orders = 0, warehouse_payments = 0, district_payments = 0;
    // Quiescent aggregate invariants use constant workspace: all district order
    // counters and payment totals must match successfully committed operations.
    for (uint64_t warehouse = 1; warehouse <= shape.warehouses; ++warehouse) {
        auto transaction = db.BeginTransaction();
        warehouse_payments += GetRow(*transaction, rel::Key(rel::Warehouse, {warehouse}), 1)[0];
        for (uint64_t district = 1; district <= shape.districts; ++district) {
            const auto row = GetRow(*transaction, rel::Key(rel::District, {warehouse, district}), 2);
            Require(row[0] >= shape.initial_orders + 1, "district order counter moved backwards");
            allocated_orders += row[0] - shape.initial_orders - 1; district_payments += row[1];
        }
        Check(transaction->Rollback());
    }
    Require(allocated_orders == totals.new_orders && warehouse_payments == totals.payment_cents &&
            district_payments == totals.payment_cents, "committed relational totals disagree with stored rows");
    const uint64_t samples = options.validation_keys ? options.validation_keys : options.queries;
    for (uint64_t i = 0; i < samples; ++i) {
        const auto warehouse = 1 + Mix(i) % shape.warehouses, district = 1 + Mix(i ^ 0xd98219) % shape.districts;
        const auto customer = 1 + Mix(i ^ 0x529728) % shape.customers, item = 1 + Mix(i ^ 0x172484) % shape.items;
        auto transaction = db.BeginTransaction(); rel::Operations operations(*transaction, shape);
        uint64_t order = 0, cents = 0; Check(operations.OrderStatusTxn(warehouse, district, customer, &order, &cents));
        const auto stock = GetRow(*transaction, rel::Key(rel::Stock, {warehouse, item}), 3);
        const auto reduction = static_cast<uint64_t>((__uint128_t{stock[2]} * rel::Shape::OrderQuantity) % 91);
        const auto quantity = 10 + (90 + 91 - reduction) % 91;
        Require(stock[1] == stock[2] * rel::Shape::OrderQuantity && stock[0] == quantity, "stock counters/quantity disagree");
        Check(transaction->Rollback());
    }
    Emit({{"event", "validation"}, {"stage", stage}, {"mode", "exact-counters-and-sampled-relations"},
        {"allocated_orders", allocated_orders}, {"payment_cents", warehouse_payments}, {"relation_samples", samples},
        {"seconds", (Ns() - begin) / 1e9}, {"status", "PASS"}});
}
void TransactionPhase(SemanticEngine& db, const Options& options, Kind kind, Totals* totals,
                      uint64_t history_base = 0) {
    const bool read_only = kind == Kind::OrderStatus || kind == Kind::StockLevel;
    const auto callers = read_only ? options.readers : options.writers;
    struct alignas(64) Caller {
        uint64_t committed = 0, conflicts = 0, empty_deliveries = 0, cents = 0;
        uint64_t reads = 0, writes = 0, scans = 0;
        Latency committed_latency;
    };
    std::vector<Caller> counters(callers);
    const auto before = db.Resources();
    const auto result = ConcurrentReadPhase(Name(kind), callers, options.queries, options.seconds * 1000000000ULL,
        [&](size_t caller) {
            return [&, caller](uint64_t ordinal, Latency& latency) {
                auto& counter = counters[caller]; const auto& shape = options.shape;
                const auto warehouse = 1 + Mix(ordinal) % shape.warehouses;
                const auto district = 1 + Mix(ordinal ^ 0xaed2b19f) % shape.districts;
                const auto customer = 1 + Mix(ordinal ^ 0xf129d348) % shape.customers;
                const uint64_t payment = 1 + Mix(ordinal ^ 0x49271ac5) % 500000;
                uint64_t order = 0, amount = 0;
                const auto begin = Ns(); auto transaction = db.BeginTransaction();
                rel::Operations operations(*transaction, shape); axiom::Status status;
                switch (kind) {
                    case Kind::NewOrder: status = operations.NewOrderTxn(warehouse, district, customer, &order); break;
                    case Kind::Payment:
                        Require(ordinal < UINT64_MAX - history_base, "payment history sequence exhausted");
                        status = operations.PaymentTxn(warehouse, district, customer, payment, history_base + ordinal + 1);
                        break;
                    case Kind::OrderStatus: status = operations.OrderStatusTxn(warehouse, district, customer, &order, &amount); break;
                    case Kind::Delivery: status = operations.DeliveryTxn(warehouse, district, ordinal + 1, &order, &amount); break;
                    case Kind::StockLevel: status = operations.StockLevelTxn(warehouse, district, options.stock_threshold, &amount); break;
                }
                if (status.ok()) status = transaction->Commit();
                if (!status.ok()) Check(transaction->Rollback());
                transaction.reset(); const auto duration = Ns() - begin; latency.Add(duration);
                counter.reads += operations.read_records; counter.writes += operations.written_records; counter.scans += operations.scanned_records;
                if (status.ok()) {
                    ++counter.committed; counter.committed_latency.Add(duration);
                    if (kind == Kind::Payment) counter.cents += payment;
                    if (kind == Kind::Delivery && !order) ++counter.empty_deliveries;
                } else if (Conflict(status)) ++counter.conflicts;
                else Check(status);
                return operations.read_records + operations.written_records + operations.scanned_records;
            };
        });
    Caller total;
    for (const auto& caller : counters) {
        total.committed += caller.committed; total.conflicts += caller.conflicts;
        total.empty_deliveries += caller.empty_deliveries; total.cents += caller.cents;
        total.reads += caller.reads; total.writes += caller.writes; total.scans += caller.scans;
        total.committed_latency.Merge(caller.committed_latency);
    }
    Require(total.committed != 0, "transaction phase committed no operations");
    if (kind == Kind::NewOrder) totals->new_orders += total.committed;
    if (kind == Kind::Payment) { totals->payments += total.committed; totals->payment_cents += total.cents; }
    if (kind == Kind::Delivery) totals->deliveries += total.committed - total.empty_deliveries;
    Json row{{"event", "phase"}, {"phase", Name(kind)}, {"measurement", "aggregate-closed-loop"},
        {"seconds", result.seconds}, {"attempts", result.latency.count}, {"committed", total.committed},
        {"conflicts", total.conflicts}, {"committed_s", total.committed / result.seconds},
        {"attempts_s", result.latency.count / result.seconds}, {"record_reads", total.reads},
        {"record_writes_attempted", total.writes}, {"records_scanned", total.scans}, {"callers", callers},
        {"caller_attempts", result.caller_calls}, {"latency_attempts", result.latency.Report()},
        {"latency_committed", total.committed_latency.Report()}, {"empty_deliveries", total.empty_deliveries}};
    row.update(ProcessIO()); Emit(row);
    Emit({{"event", "resources"}, {"phase", Name(kind)}, {"before", before}, {"after", db.Resources()}});
}
}

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        const auto options = Parse(argc, argv); const auto& shape = options.shape;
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
        auto settings = SemanticEngine::BuildSettings(options.path, expected, production, raw_capacity);
        const auto actual = SemanticEngine::Configuration(settings);
        if (production && actual != expected)
            throw std::runtime_error("production configuration drift: " + Json::diff(expected, actual).dump());
        const auto index_records = shape.warehouses * shape.districts * shape.initial_orders;
        Json config{{"event", "config"}, {"driver", "relational-v1"}, {"profile", options.profile},
            {"engine_config", actual}, {"public_api", true}, {"records", shape.records},
            {"table_rows", shape.records - index_records}, {"secondary_index_entries", index_records},
            {"target_records", options.target_records}, {"warehouses", shape.warehouses}, {"districts", shape.districts},
            {"customers", shape.customers}, {"items", shape.items}, {"initial_orders", shape.initial_orders}, {"lines", shape.lines},
            {"stock_window", shape.stock_window}, {"stock_threshold", options.stock_threshold}, {"value_bytes", shape.value_bytes},
            {"writers", options.writers}, {"read_callers", options.readers}, {"phase_seconds", options.seconds},
            {"queries", options.queries}, {"validation_keys", options.validation_keys},
            {"isolation", "snapshot-with-tracked-point-write-conflicts"}, {"workload", "five-TPC-C-style-transaction-phases"},
            {"tpc_c_compliant", false}, {"point_read_execution", rel::kPointReadExecution}};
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
        Totals totals;
        for (const auto kind : {Kind::NewOrder, Kind::Payment, Kind::OrderStatus, Kind::Delivery, Kind::StockLevel}) {
            TransactionPhase(*db, options, kind, &totals);
            Timed(std::string(Name(kind)) + "-flush", [&] { db->Flush(); });
        }
        ValidateUpdated(*db, options, totals, "updated");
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
