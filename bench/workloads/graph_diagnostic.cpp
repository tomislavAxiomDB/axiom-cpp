// Continue a completed graph using the unchanged workload operations. Profiling
// brackets are outside the shared caller loop; this is not an acceptance run.
#include "semantic_engine.h"
#include "concurrent_read_phase.h"
#include <fcntl.h>
#include <unistd.h>

namespace {
class GraphProfileControl {
public:
    ~GraphProfileControl() { if (ack_ >= 0) ::close(ack_); }
    void Open(const std::string& control, const std::string& ack) {
        Require(control.empty() == ack.empty(), "both perf FIFOs are required");
        if (control.empty()) return;
        control_.open(control);
        ack_ = ::open(ack.c_str(), O_RDWR | O_CLOEXEC);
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
GraphProfileControl* graph_profile = nullptr;
SemanticEngine* graph_database = nullptr;

template<class Factory>
ConcurrentReadResult ProfiledGraphPhase(const std::string& phase, size_t callers,
                                       uint64_t calls, uint64_t duration, Factory factory) {
    Require(graph_profile && graph_database, "diagnostic context missing");
    const auto before = graph_database->Resources();
    graph_profile->Command("enable");
    Emit({{"event", "diagnostic-start"}, {"phase", phase}, {"monotonic_ns", Ns()}});
    auto result = ConcurrentReadPhase(phase, callers, calls, duration, std::move(factory));
    Emit({{"event", "diagnostic-end"}, {"phase", phase}, {"monotonic_ns", Ns()}});
    graph_profile->Command("disable");
    Emit({{"event", "diagnostic-resources"}, {"phase", phase},
          {"before", before}, {"after", graph_database->Resources()}});
    return result;
}
}

#define ConcurrentReadPhase ProfiledGraphPhase
#define main GraphBenchmarkMain
#include "graph.cpp"
#undef main
#undef ConcurrentReadPhase

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        std::string prior_path, control_path, ack_path;
        std::vector<char*> ordinary{argv[0]};
        for (int i = 1; i < argc; i += 2) {
            Require(i + 1 < argc, "missing diagnostic option value");
            const std::string name = argv[i];
            if (name == "--prior-results") prior_path = argv[i + 1];
            else if (name == "--perf-control") control_path = argv[i + 1];
            else if (name == "--perf-ack") ack_path = argv[i + 1];
            else { ordinary.push_back(argv[i]); ordinary.push_back(argv[i + 1]); }
        }
        const auto options = Parse(static_cast<int>(ordinary.size()), ordinary.data());
        Require(!prior_path.empty() && !options.check_config, "completed prior results required");
        Require(control_path.empty() == ack_path.empty(), "both perf FIFOs are required");
        const graph_workload::Model model(options.records, options.degree);
        Json config, complete;
        std::ifstream prior(prior_path); Require(bool(prior), "cannot read prior results");
        for (std::string line; std::getline(prior, line);) {
            const auto row = Json::parse(line);
            if (row.at("event") == "config") { Require(config.is_null(), "duplicate prior configuration"); config = row; }
            if (row.at("event") == "complete") { Require(complete.is_null(), "duplicate completion"); complete = row; }
            Require(row.at("event") != "failure", "prior run failed");
        }
        Require(config.at("driver") == "graph-v1" && complete.at("status") == "PASS", "prior run incomplete");
        const Json dimensions{{"records", model.records}, {"vertices", model.vertices}, {"edges", model.edges},
            {"maximum_out_degree", model.degree}, {"value_bytes", options.value_bytes}, {"writers", options.writers},
            {"read_callers", options.readers}, {"read_seconds", options.seconds}, {"queries", options.queries},
            {"scan_lengths", options.scan_lengths}, {"validation_keys", options.validation_keys}, {"profile", options.profile}};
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
        Emit({{"event", "diagnostic-config"}, {"prior_results", prior_path}, {"engine_config", actual},
              {"pid", getpid()}, {"db", options.path}, {"phases", "all-graph-reads"}, {"representative_acceptance", false}});
        std::unique_ptr<SemanticEngine> db;
        Timed("diagnostic-open", [&] { db = std::make_unique<SemanticEngine>(options.path, settings); });
        Validate(*db, options, model, "before-diagnostic");
        GraphProfileControl profile; profile.Open(control_path, ack_path);
        graph_profile = &profile; graph_database = db.get();
        ReadWorkload(*db, options, model);
        graph_profile = nullptr; graph_database = nullptr;
        Validate(*db, options, model, "after-diagnostic");
        Timed("diagnostic-close", [&] { db->Close(); db.reset(); });
        Timed("diagnostic-reopen", [&] { db = std::make_unique<SemanticEngine>(options.path, settings); });
        Validate(*db, options, model, "diagnostic-reopened");
        Emit({{"event", "resources"}, {"phase", "diagnostic-reopened"}, {"after", db->Resources()}});
        Timed("diagnostic-final-close", [&] { db->Close(); db.reset(); });
        Emit({{"event", "diagnostic-complete"}, {"status", "PASS"}, {"representative_acceptance", false}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
