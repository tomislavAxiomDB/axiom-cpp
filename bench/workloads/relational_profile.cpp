// Diagnostic fresh-load driver. Reuses the ordinary workload operations,
// dimensions, ordering and validation; only Payment/Delivery are recorded.
// The main sequence below matches relational.cpp. Never use instrumented
// rates as representative acceptance.
#define main RelationalBenchmarkMain
#include "relational.cpp"
#undef main
#include <fcntl.h>
#include <unistd.h>

namespace {
class ProfileControl {
public:
    ~ProfileControl() { if (ack_ >= 0) ::close(ack_); }
    void Open(const std::string& control, const std::string& ack) {
        Require(!control.empty() && !ack.empty(), "both perf FIFOs are required");
        control_.open(control);
        ack_ = ::open(ack.c_str(), O_RDWR | O_CLOEXEC);
        Require(bool(control_) && ack_ >= 0, "cannot open perf control FIFOs");
    }
    void Command(const char* command) {
        control_ << command << '\n' << std::flush;
        std::string response;
        for (char byte = 0;;) {
            const auto count = ::read(ack_, &byte, 1);
            if (count < 0 && errno == EINTR) continue;
            Require(count == 1, "perf acknowledgement read failed");
            if (byte == '\n') break;
            if (byte) response += byte;
        }
        Require(response == "ack", "perf control did not acknowledge");
    }
private:
    std::ofstream control_;
    int ack_ = -1;
};
} // namespace

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        ProfileControl profile;
        std::vector<char*> ordinary{argv[0]};
        std::string control_path, ack_path;
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "missing profiling option value");
            const std::string name = argv[i];
            if (name == "--perf-control") control_path = argv[i + 1];
            else if (name == "--perf-ack") ack_path = argv[i + 1];
            else { ordinary.push_back(argv[i]); ordinary.push_back(argv[i + 1]); }
        }
        const auto options = Parse(static_cast<int>(ordinary.size()), ordinary.data());
        const auto& shape = options.shape;
        if (!options.check_config) profile.Open(control_path, ack_path);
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
            {"tpc_c_compliant", false}};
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
            const bool capture = kind == Kind::Payment || kind == Kind::Delivery;
            if (capture) {
                profile.Command("enable");
                Emit({{"event", "diagnostic-start"}, {"phase", Name(kind)},
                      {"pid", getpid()}, {"monotonic_ns", Ns()}});
            }
            TransactionPhase(*db, options, kind, &totals);
            if (capture) {
                Emit({{"event", "diagnostic-end"}, {"phase", Name(kind)},
                      {"pid", getpid()}, {"monotonic_ns", Ns()}});
                profile.Command("disable");
            }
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
