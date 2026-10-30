#include "semantic_engine.h"
#include "concurrent_read_phase.h"
#include "graph_model.h"
#include <charconv>

namespace {
struct GraphOptions {
    std::string path, profile, profile_lock;
    uint64_t records = 0, degree = 0, queries = 0, seconds = 0, validation_keys = 0;
    size_t writers = 0, readers = 0, value_bytes = 0;
    std::vector<uint64_t> scan_lengths;
    bool check_config = false;
};
uint64_t Number(const std::string& value) {
    uint64_t number = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    Require(!value.empty() && parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size(), "unsigned integer required");
    return number;
}
GraphOptions Parse(int argc, char** argv) {
    GraphOptions options;
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "missing option value");
        const std::string name = argv[i], value = argv[i + 1];
        if (name == "--db") { options.path = value; continue; }
        if (name == "--profile") { options.profile = value; continue; }
        if (name == "--profile-lock") { options.profile_lock = value; continue; }
        if (name == "--scan-lengths") {
            size_t begin = 0;
            do {
                const auto end = value.find(',', begin);
                options.scan_lengths.push_back(Number(value.substr(begin, end - begin)));
                if (end == std::string::npos) break;
                begin = end + 1;
            } while (true);
            continue;
        }
        const auto number = Number(value);
        if (name == "--records") options.records = number;
        else if (name == "--degree") options.degree = number;
        else if (name == "--queries") options.queries = number;
        else if (name == "--read-seconds") options.seconds = number;
        else if (name == "--writers") options.writers = number;
        else if (name == "--readers") options.readers = number;
        else if (name == "--value-bytes") options.value_bytes = number;
        else if (name == "--validation-keys") options.validation_keys = number;
        else if (name == "--check-config") { Require(number <= 1, "invalid check-config flag"); options.check_config = number; }
        else throw std::invalid_argument("unknown option: " + name);
    }
    Require(!options.path.empty() && options.records && options.records <= 1000000000 &&
            options.degree && options.writers && options.readers && options.queries &&
            options.writers <= options.records && options.readers <= 96 && options.writers <= 16 &&
            options.value_bytes <= 16384 && !options.scan_lengths.empty() &&
            options.validation_keys <= options.records, "invalid graph dimensions");
    for (const auto length : options.scan_lengths) Require(length != 0 && length <= options.records, "invalid scan length");
    Require(options.profile == "correctness-fixture" || options.profile == "validated-production-v1", "explicit profile required");
    if (options.profile == "correctness-fixture")
        Require(options.records <= 100003 && options.seconds == 0, "fixture resources cannot run a representative benchmark");
    else {
        Require(!options.profile_lock.empty() && options.readers == 96 && options.writers == 16 && options.seconds == 60,
                "representative graph requires recorded profile and established caller counts/durations");
        Require(options.validation_keys != 0, "representative graph requires an explicit validation sample count");
    }
    return options;
}
uint64_t Mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL; return x ^ (x >> 31);
}
void Report(const std::string& phase, const ConcurrentReadResult& result, size_t callers) {
    Json row{{"event", "phase"}, {"phase", phase}, {"measurement", "aggregate-closed-loop"},
        {"seconds", result.seconds}, {"calls", result.latency.count}, {"calls_s", result.latency.count / result.seconds},
        {"records", result.keys}, {"records_s", result.keys / result.seconds}, {"callers", callers},
        {"caller_calls", result.caller_calls}, {"latency", result.latency.Report()}};
    row.update(ProcessIO()); Emit(row);
}
template<class Function> void Timed(const std::string& phase, Function function) {
    const auto begin = Ns(); function();
    Json row{{"event", "maintenance"}, {"phase", phase}, {"seconds", (Ns() - begin) / 1e9}};
    row.update(ProcessIO()); Emit(row);
}
void ValidateValue(const std::string& key, const std::vector<uint8_t>& value, std::vector<uint8_t>* expected) {
    graph_workload::Payload(key, expected); Require(value == *expected, "graph point payload mismatch");
}
void Validate(SemanticEngine& db, const GraphOptions& options, const graph_workload::Model& model, const char* stage) {
    const auto begin = Ns();
    const uint64_t count = options.validation_keys ? options.validation_keys : model.records;
    std::vector<uint8_t> value, expected(options.value_bytes);
    for (uint64_t i = 0; i < count; ++i) {
        // Pin both namespace ends and adjacency boundary cases in the sample.
        const uint64_t boundaries[]{0, model.vertices - 1, model.vertices, model.records - 1};
        const auto ordinal = count == model.records ? i : i < std::size(boundaries) ? boundaries[i] : Mix(i) % model.records;
        const auto key = model.Key(ordinal); Check(db.Get(key, &value)); ValidateValue(key, value, &expected);
    }
    uint64_t scanned = 0;
    if (count == model.records) {
        auto cursor = db.NewIterator(); cursor->SeekToFirst();
        for (uint64_t vertex = 0; vertex < model.vertices; ++vertex) {
            for (uint64_t rank = 0; rank < model.Degree(vertex); ++rank) {
                const auto key = axiom::encoding::Edge(vertex, 0, model.Neighbor(vertex, rank));
                graph_workload::Payload(key, &expected);
                Require(cursor->Valid() && cursor->key().ToString() == key &&
                        cursor->value().ToString() == std::string(expected.begin(), expected.end()), "graph adjacency ordering mismatch");
                cursor->Next(); ++scanned;
            }
        }
        for (uint64_t vertex = 0; vertex < model.vertices; ++vertex) {
            const auto key = axiom::encoding::Vertex(vertex); graph_workload::Payload(key, &expected);
            Require(cursor->Valid() && cursor->key().ToString() == key &&
                    cursor->value().ToString() == std::string(expected.begin(), expected.end()), "graph vertex scan mismatch");
            cursor->Next(); ++scanned;
        }
        Require(!cursor->Valid(), "graph contains extra keys"); Check(cursor->status());
    }
    Emit({{"event", "validation"}, {"stage", stage}, {"mode", count == model.records ? "exhaustive" : "sampled"},
          {"point_checks", count}, {"scanned_records", scanned}, {"seconds", (Ns() - begin) / 1e9}, {"status", "PASS"}});
}
void ReadWorkload(SemanticEngine& db, const GraphOptions& options, const graph_workload::Model& model) {
    Report("vertex-get", ConcurrentReadPhase("vertex-get", options.readers, options.queries, options.seconds * 1000000000ULL,
        [&](size_t) {
            return [&, value = std::vector<uint8_t>(), expected = std::vector<uint8_t>(options.value_bytes)]
                    (uint64_t ordinal, Latency& latency) mutable {
                const auto key = axiom::encoding::Vertex(Mix(ordinal) % model.vertices);
                const auto begin = Ns(); const auto status = db.Get(key, &value); latency.Add(Ns() - begin);
                Check(status); ValidateValue(key, value, &expected); return uint64_t{1};
            };
        }), options.readers);
    for (const auto length : options.scan_lengths) for (const bool properties : {false, true}) {
        const auto phase = std::string(properties ? "traversal" : "adjacency") + std::to_string(length);
        const auto before = db.Resources();
        auto result = ConcurrentReadPhase(phase, options.readers, options.queries, options.seconds * 1000000000ULL,
            [&](size_t) {
                return [&, cursor = db.NewIterator(), expected = std::vector<uint8_t>(options.value_bytes), value = std::vector<uint8_t>()]
                        (uint64_t ordinal, Latency& latency) mutable {
                    const auto vertex = Mix(ordinal) % model.vertices;
                    const auto prefix = axiom::encoding::AdjacencyPrefix(vertex, 0);
                    const auto count = std::min(length, model.Degree(vertex));
                    const auto begin = Ns(); cursor->Seek(prefix);
                    for (uint64_t rank = 0; rank < count; ++rank) {
                        const auto neighbor = model.Neighbor(vertex, rank);
                        const auto key = axiom::encoding::Edge(vertex, 0, neighbor); graph_workload::Payload(key, &expected);
                        Require(cursor->Valid() && cursor->key().ToString() == key &&
                                cursor->value().ToString() == std::string(expected.begin(), expected.end()), "short adjacency result mismatch");
                        if (properties) {
                            const auto property_key = axiom::encoding::Vertex(neighbor);
                            Check(db.Get(property_key, &value)); ValidateValue(property_key, value, &expected);
                        }
                        cursor->Next();
                    }
                    Check(cursor->status());
                    if (count == model.Degree(vertex) && cursor->Valid())
                        Require(cursor->key().size() < prefix.size() || cursor->key().view().substr(0, prefix.size()) != prefix,
                                "graph has an extra edge in the requested prefix");
                    latency.Add(Ns() - begin); return count * (properties ? 2 : 1);
                };
            });
        Report(phase, result, options.readers);
        Emit({{"event", "resources"}, {"phase", phase}, {"before", before}, {"after", db.Resources()}});
    }
}
}

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        const auto options = Parse(argc, argv);
        const graph_workload::Model model(options.records, options.degree);
        const bool production = options.profile == "validated-production-v1";
#ifdef AXIOM_WORKLOAD_ROCKSDB
        const char* engine = "rocksdb";
#else
        const char* engine = "axiom";
#endif
        Json expected; uint64_t raw_capacity = 0;
        if (production) {
            std::ifstream input(options.profile_lock); Require(bool(input), "cannot read recorded production profile");
            Json profile; input >> profile;
            Require(profile.at("profile") == options.profile, "production profile identity mismatch");
            expected = profile.at("engines").at(engine);
            raw_capacity = profile.at("raw_capacity_bytes").get<uint64_t>();
        }
        auto settings = SemanticEngine::BuildSettings(options.path, expected, production, raw_capacity);
        const auto actual = SemanticEngine::Configuration(settings);
        if (production && actual != expected)
            throw std::runtime_error("production configuration drift: " + Json::diff(expected, actual).dump());
        Json config{{"event", "config"}, {"driver", "graph-v1"}, {"profile", options.profile},
            {"engine_config", actual}, {"records", model.records}, {"vertices", model.vertices}, {"edges", model.edges},
            {"maximum_out_degree", model.degree}, {"value_bytes", options.value_bytes}, {"key_bytes", {{"vertex", 9}, {"edge", 21}}},
            {"writers", options.writers}, {"read_callers", options.readers}, {"read_seconds", options.seconds},
            {"queries", options.queries}, {"scan_lengths", options.scan_lengths}, {"validation_keys", options.validation_keys},
            {"model", "directed-cyclic-adjacency-with-vertex-properties"}, {"public_api", true}};
        config["storage_namespace"] = production && std::string(engine) == "axiom"
            ? std::filesystem::path(options.path).filename().string() : "";
        config.update(actual); Emit(config);
        if (options.check_config) return 0;
        Require(!std::filesystem::exists(options.path), "new workload path must not exist");
        SemanticEngine::CheckStorage(settings, true);
        std::unique_ptr<SemanticEngine> db;
        Timed("open", [&] { db = std::make_unique<SemanticEngine>(options.path, settings); });
        Report("load", ConcurrentLoadPhase("load", options.writers, model.records, [&](size_t) {
            return [&, value = std::vector<uint8_t>(options.value_bytes)](uint64_t ordinal, Latency& latency) mutable {
                const auto key = model.Key(ordinal); graph_workload::Payload(key, &value);
                const auto begin = Ns(); const auto status = db->Put(key, {value.data(), value.size()}); latency.Add(Ns() - begin);
                Check(status); return uint64_t{1};
            };
        }, NoLoadFinish{}, LoadClaimLimit(actual, options.writers,
            options.value_bytes + model.Key(model.records - 1).size())), options.writers);
        Timed("flush", [&] { db->Flush(); });
        Validate(*db, options, model, "loaded");
        Emit({{"event", "resources"}, {"phase", "loaded"}, {"after", db->Resources()}});
        ReadWorkload(*db, options, model);
        Timed("close", [&] { db->Close(); db.reset(); });
        SemanticEngine::RequireExisting(settings);
        Timed("reopen", [&] { db = std::make_unique<SemanticEngine>(options.path, settings); });
        Validate(*db, options, model, "reopened");
        Emit({{"event", "resources"}, {"phase", "reopened"}, {"after", db->Resources()}});
        Timed("final-close", [&] { db->Close(); db.reset(); });
        struct rusage usage{}; Require(getrusage(RUSAGE_SELF, &usage) == 0, "process RSS unavailable");
        Emit({{"event", "complete"}, {"status", "PASS"}, {"peak_rss_kib", usage.ru_maxrss}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
