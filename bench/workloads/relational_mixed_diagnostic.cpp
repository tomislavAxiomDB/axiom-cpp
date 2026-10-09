// Continue a completed mixed population for CPU/wait attribution. Engine
// settings and operations are unchanged; this is never performance acceptance.
#define AXIOM_RELATIONAL_MIXED_LIBRARY_ONLY
#include "relational_mixed.cpp"
#include <fcntl.h>
#include <unistd.h>

namespace {
class CaptureControl {
public:
    ~CaptureControl() { if (ack_ >= 0) ::close(ack_); }
    void Open(const std::string& control, const std::string& ack) {
        Require(control.empty() == ack.empty(), "both perf FIFOs are required");
        if (control.empty()) return;
        control_.open(control); ack_ = ::open(ack.c_str(), O_RDWR | O_CLOEXEC);
        Require(bool(control_) && ack_ >= 0, "cannot open perf control FIFOs");
    }
    void Command(const char* command) {
        if (ack_ < 0) return;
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
}

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        std::string prior_path, mixed_path, control_path, ack_path;
        std::vector<char*> ordinary{argv[0]};
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "missing diagnostic option value");
            const std::string name = argv[i];
            if (name == "--prior-results") prior_path = argv[i + 1];
            else if (name == "--mixed-profile") mixed_path = argv[i + 1];
            else if (name == "--perf-control") control_path = argv[i + 1];
            else if (name == "--perf-ack") ack_path = argv[i + 1];
            else { ordinary.push_back(argv[i]); ordinary.push_back(argv[i + 1]); }
        }
        const auto options = Parse(static_cast<int>(ordinary.size()), ordinary.data(), true);
        MixedProfile mixed(mixed_path);
        Require(!prior_path.empty() && !options.check_config, "completed prior mixed results required");
        Json config, complete;
        std::array<std::vector<uint64_t>, 2> attempts;
        std::ifstream input(prior_path); Require(bool(input), "cannot read prior results");
        for (std::string line; std::getline(input, line);) {
            const auto row = Json::parse(line); const auto event = row.at("event");
            Require(event != "failure", "prior run failed");
            if (event == "config" || event == "diagnostic-config") {
                Require(config.is_null(), "duplicate prior configuration"); config = row;
            }
            if (event == "complete" || event == "diagnostic-complete") {
                Require(complete.is_null(), "duplicate completion"); complete = row;
            }
            if (event == "phase" && row.at("phase") == "mixed-warmup") attempts[0] = row.at("caller_attempts").get<std::vector<uint64_t>>();
            if (event == "phase" && row.at("phase") == "mixed-measurement") attempts[1] = row.at("caller_attempts").get<std::vector<uint64_t>>();
        }
        Require(config.at("driver") == "relational-mixed-v1" && complete.at("status") == "PASS", "prior mixed run incomplete");
        const auto& shape = options.shape;
        const Json dimensions{{"records", shape.records}, {"warehouses", shape.warehouses},
            {"districts", shape.districts}, {"customers", shape.customers}, {"items", shape.items},
            {"initial_orders", shape.initial_orders}, {"lines", shape.lines}, {"stock_window", shape.stock_window},
            {"stock_threshold", options.stock_threshold}, {"value_bytes", shape.value_bytes},
            {"writers", options.writers}, {"read_callers", options.readers},
            {"validation_keys", options.validation_keys}, {"profile", options.profile}};
        for (auto it = dimensions.begin(); it != dimensions.end(); ++it)
            Require(config.at(it.key()) == it.value(), ("prior workload differs: " + it.key()).c_str());
        Require(mixed.json == config.at("mixed_profile"), "prior mixed protocol differs");
        const auto callers = mixed.Callers(options.writers);
        Require(config.at("transaction_callers") == callers, "prior transaction pool differs");
        Require(attempts[0].size() == callers && attempts[1].size() == callers, "prior caller coverage missing");
        uint64_t maximum = 0;
        for (size_t i = 0; i < callers; ++i) {
            Require(attempts[0][i] <= UINT64_MAX - attempts[1][i], "prior query sequence exhausted");
            maximum = std::max(maximum, attempts[0][i] + attempts[1][i]);
        }
        const uint64_t previous_base = complete.value("ordinal_base", uint64_t{0});
        Require(maximum <= (UINT64_MAX - previous_base) / callers, "prior query sequence exhausted");
        const uint64_t ordinal_base = previous_base + maximum * callers;
        const bool production = options.profile == "validated-production-v1";
        Json expected; uint64_t capacity = 0;
        if (production) {
            std::ifstream profile_input(options.profile_lock); Require(bool(profile_input), "cannot read recorded profile");
            Json profile; profile_input >> profile; Require(profile.at("profile") == options.profile, "profile mismatch");
            expected = profile.at("engines").at("axiom"); capacity = profile.at("raw_capacity_bytes");
            Require(config.at("storage_namespace") == std::filesystem::path(options.path).filename().string(), "prior namespace differs");
        }
        auto settings = SemanticEngine::BuildSettings(options.path, expected, production, capacity);
        const auto actual = SemanticEngine::Configuration(settings);
        Require(actual == config.at("engine_config") && (!production || actual == expected), "engine configuration drift");
        SemanticEngine::RequireExisting(settings); SemanticEngine::CheckStorage(settings, false);
        // Diagnostic duration is explicit; preserve the prior mix, seed and
        // sample cadence, and retain both counted warmup and timed outcomes.
        Require(options.seconds <= UINT64_MAX / 1000000000ULL, "diagnostic duration overflow");
        mixed.warmup_ns = 0; mixed.measurement_ns = options.seconds * 1000000000ULL;
        CaptureControl control; control.Open(control_path, ack_path);
        Json diagnostic = config;
        diagnostic.update({{"event", "diagnostic-config"}, {"prior_results", prior_path},
            {"prior_totals", complete}, {"pid", getpid()}, {"db", options.path},
            {"diagnostic_seconds", options.seconds}, {"ordinal_base", ordinal_base},
            {"representative_acceptance", false}});
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
        diagnostic.update({{"elapsed_stage_timing", true}, {"elapsed_stage_scope", "StockLevel exclusive wall and thread CPU"}});
#endif
        Emit(diagnostic);
        Totals totals{complete.at("new_orders"), complete.at("payments"), complete.at("payment_cents"), complete.at("delivered_orders")};
        std::unique_ptr<SemanticEngine> db;
        Timed("diagnostic-open", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        ValidateUpdated(*db, options, totals, "before-diagnostic");
        control.Command("enable"); Emit({{"event", "diagnostic-start"}, {"phase", "mixed"}, {"monotonic_ns", Ns()}});
        const auto added = MixedRun(*db, options, mixed, ordinal_base);
        Emit({{"event", "diagnostic-end"}, {"phase", "mixed"}, {"monotonic_ns", Ns()}}); control.Command("disable");
        totals.new_orders += added.new_orders; totals.payments += added.payments;
        totals.payment_cents += added.payment_cents; totals.deliveries += added.deliveries;
        ValidateUpdated(*db, options, totals, "after-diagnostic"); ValidateHistory(*db, options, totals);
        control.Command("enable"); Emit({{"event", "diagnostic-start"}, {"phase", "close"}, {"monotonic_ns", Ns()}});
        Timed("diagnostic-close", [&] { db->Close(); db.reset(); });
        Emit({{"event", "diagnostic-end"}, {"phase", "close"}, {"monotonic_ns", Ns()}}); control.Command("disable");
        Timed("diagnostic-reopen", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        ValidateUpdated(*db, options, totals, "diagnostic-reopened"); ValidateHistory(*db, options, totals);
        Timed("diagnostic-final-close", [&] { db->Close(); db.reset(); });
        Emit({{"event", "diagnostic-complete"}, {"status", "PASS"}, {"ordinal_base", ordinal_base},
            {"new_orders", totals.new_orders}, {"payments", totals.payments},
            {"payment_cents", totals.payment_cents}, {"delivered_orders", totals.deliveries}});
        return 0;
    } catch (const std::exception& error) { Emit({{"event", "failure"}, {"message", error.what()}}); return 1; }
}
