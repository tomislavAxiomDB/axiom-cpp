// Continue a completed relational database for a focused transaction diagnostic.
// Reuse the exact workload, settings, and validation; never load or replace it.
#define main RelationalBenchmarkMain
#include "relational.cpp"
#undef main
#include <fcntl.h>
#include <unistd.h>

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        std::string prior_path, control_path, ack_path;
        Kind kind = Kind::NewOrder;
        bool modifying = false;
        std::vector<char*> ordinary{argv[0]};
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "missing diagnostic option value");
            const std::string name = argv[i];
            if (name == "--prior-results") prior_path = argv[i + 1];
            else if (name == "--perf-control") control_path = argv[i + 1];
            else if (name == "--perf-ack") ack_path = argv[i + 1];
            else if (name == "--diagnostic-phase") {
                const std::string phase = argv[i + 1];
                Require(phase == "new-order" || phase == "delivery" || phase == "payment" ||
                        phase == "modifying", "unsupported continuation phase");
                modifying = phase == "modifying";
                kind = phase == "delivery" ? Kind::Delivery : phase == "payment" ? Kind::Payment : Kind::NewOrder;
            }
            else { ordinary.push_back(argv[i]); ordinary.push_back(argv[i + 1]); }
        }
        const auto options = Parse(static_cast<int>(ordinary.size()), ordinary.data());
        Require(!prior_path.empty() && !options.check_config, "completed prior results required");
        Require(control_path.empty() == ack_path.empty(), "both perf FIFOs are required");
        Json config, complete;
        std::ifstream prior(prior_path); Require(bool(prior), "cannot read prior results");
        for (std::string line; std::getline(prior, line);) {
            const auto row = Json::parse(line);
            if (row.at("event") == "config") { Require(config.is_null(), "duplicate prior configuration"); config = row; }
            if (row.at("event") == "complete") { Require(complete.is_null(), "duplicate completion"); complete = row; }
            Require(row.at("event") != "failure", "prior run failed");
        }
        Require(config.at("driver") == "relational-v1" && complete.at("status") == "PASS", "prior run incomplete");
        const auto& shape = options.shape;
        const Json dimensions{{"records", shape.records}, {"warehouses", shape.warehouses},
            {"districts", shape.districts}, {"customers", shape.customers}, {"items", shape.items},
            {"initial_orders", shape.initial_orders}, {"lines", shape.lines}, {"stock_window", shape.stock_window},
            {"stock_threshold", options.stock_threshold}, {"value_bytes", shape.value_bytes},
            {"writers", options.writers}, {"read_callers", options.readers}, {"phase_seconds", options.seconds},
            {"queries", options.queries}, {"validation_keys", options.validation_keys}, {"profile", options.profile}};
        for (auto it = dimensions.begin(); it != dimensions.end(); ++it)
            Require(config.at(it.key()) == it.value(), ("prior workload differs: " + it.key()).c_str());
        const bool production = options.profile == "validated-production-v1";
        Json expected; uint64_t raw_capacity = 0;
        if (production) {
            std::ifstream input(options.profile_lock); Require(bool(input), "cannot read recorded profile");
            Json profile; input >> profile; Require(profile.at("profile") == options.profile, "profile mismatch");
            expected = profile.at("engines").at("axiom"); raw_capacity = profile.at("raw_capacity_bytes");
            Require(config.at("storage_namespace") == std::filesystem::path(options.path).filename().string(),
                    "diagnostic must continue the bound prior namespace");
        }
        auto settings = SemanticEngine::BuildSettings(options.path, expected, production, raw_capacity);
        const auto actual = SemanticEngine::Configuration(settings);
        Require(actual == config.at("engine_config") && (!production || actual == expected), "engine configuration drift");
        SemanticEngine::RequireExisting(settings); SemanticEngine::CheckStorage(settings, false);
        Totals totals{complete.at("new_orders"), complete.at("payments"), complete.at("payment_cents"), complete.at("delivered_orders")};
        Emit({{"event", "diagnostic-config"}, {"prior_results", prior_path}, {"prior_totals", complete},
              {"engine_config", actual}, {"pid", getpid()}, {"db", options.path}, {"phase", modifying ? "modifying" : Name(kind)},
              {"representative_acceptance", false}});
        std::unique_ptr<SemanticEngine> db;
        Timed("diagnostic-open", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        ValidateUpdated(*db, options, totals, "before-diagnostic");
        std::ofstream control;
        struct AckFd {
            int value = -1;
            ~AckFd() { if (value >= 0) ::close(value); }
        } ack;
        if (!control_path.empty()) {
            control.open(control_path); ack.value = ::open(ack_path.c_str(), O_RDWR | O_CLOEXEC);
            Require(bool(control) && ack.value >= 0, "cannot open perf control FIFOs");
        }
        const auto command = [&](const char* value) {
            if (control_path.empty()) return;
            control << value << '\n' << std::flush;
            // perf versions may include the terminating NUL in their ack.
            std::string response;
            for (char byte = 0;;) {
                const auto count = ::read(ack.value, &byte, 1);
                if (count < 0 && errno == EINTR) continue;
                Require(count == 1, "perf acknowledgement read failed");
                if (byte == '\n') break;
                if (byte) response += byte;
            }
            Require(response == "ack", "perf control did not acknowledge");
        };
        const auto phases = modifying ? std::vector<Kind>{Kind::NewOrder, Kind::Payment} : std::vector<Kind>{kind};
        for (const auto phase : phases) {
            uint64_t history_base = 0;
            if (phase == Kind::Payment) {
                // Continue above the actual persisted key frontier, including
                // holes left by failed transaction ordinals. No key overwrite.
                const auto lower = rel::Prefix(rel::History, {});
                const auto upper = axiom::encoding::PrefixSuccessor(lower);
                Require(bool(upper), "history prefix has no upper bound");
                axiom::ReadOptions read; read.iterate_lower_bound = lower; read.iterate_upper_bound = *upper;
                auto cursor = db->NewIterator(read); cursor->SeekToLast();
                if (cursor->Valid()) {
                    const auto primary = rel::DecodePrimary(cursor->key(), lower.size());
                    Require(primary.size() == 1, "invalid history key");
                    history_base = primary[0];
                }
                Check(cursor->status());
            }
            command("enable");
            Emit({{"event", "diagnostic-start"}, {"phase", Name(phase)},
                  {"history_base", history_base}, {"monotonic_ns", Ns()}});
            TransactionPhase(*db, options, phase, &totals, history_base);
            Emit({{"event", "diagnostic-end"}, {"phase", Name(phase)}, {"monotonic_ns", Ns()}});
            command("disable");
            Timed("diagnostic-flush", [&] { db->Flush(); });
        }
        ValidateUpdated(*db, options, totals, "after-diagnostic");
        Timed("diagnostic-close", [&] { db->Close(); db.reset(); });
        Timed("diagnostic-reopen", [&] { db = std::make_unique<SemanticEngine>(options.path, settings, true); });
        ValidateUpdated(*db, options, totals, "diagnostic-reopened");
        Timed("diagnostic-final-close", [&] { db->Close(); db.reset(); });
        Emit({{"event", "diagnostic-complete"}, {"status", "PASS"}, {"new_orders", totals.new_orders},
              {"payments", totals.payments}, {"payment_cents", totals.payment_cents}, {"delivered_orders", totals.deliveries}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
