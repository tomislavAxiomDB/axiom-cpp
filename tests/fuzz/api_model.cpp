// A byte-program frontend for the established public-API reference model.
// Each 16-byte instruction directly describes one operation; shrinking/removing
// instructions preserves the choices in the remaining program.
#include "../support/model_fixture.h"
#include <cstdlib>

namespace {
constexpr size_t kInstructionBytes = 16;
constexpr size_t kKeys = 16, kSnapshots = 2, kValueBytes = 12000;
std::filesystem::path parent;

struct Artifact {
    std::filesystem::path root;
    bool keep = true;
    Artifact() {
        auto pattern = (parent / "api-model-XXXXXX").string();
        Require(mkdtemp(pattern.data()) != nullptr, "cannot create API model fixture");
        root = pattern;
    }
    ~Artifact() {
        if (keep) return;
        std::error_code error;
        std::filesystem::remove_all(root, error);
        if (error) { std::cerr << "cannot clean API model fixture " << root << '\n'; std::abort(); }
    }
};

Json Mutation(const uint8_t* cell, const std::vector<std::string>& keys,
              bool ranges, size_t offset = 0) {
    const size_t kind = (cell[6] + offset) % (ranges ? 4 : 3);
    size_t first = (cell[2] + offset) % keys.size(), last = cell[3] % keys.size();
    Json change{{"family", (cell[1] + offset) % 3}, {"key", Hex(keys[first])}};
    if (kind == 1) change["kind"] = "delete";
    else if (kind == 3) {
        if (first > last) std::swap(first, last);
        if (first == last) { if (last + 1 < keys.size()) ++last; else --first; }
        change["kind"] = "range"; change["key"] = Hex(keys[first]); change["end"] = Hex(keys[last]);
    } else {
        // Reuse the established 12,000-byte value fixture. The instruction's
        // eight literal bytes also generate values spanning record pages.
        std::string value(size_t(cell[7]) * kValueBytes / UINT8_MAX, '\0');
        for (size_t i = 0; i < value.size(); ++i) value[i] = char(cell[8 + i % 8]);
        change["kind"] = kind == 0 ? "put" : "merge"; change["value"] = Hex(value);
    }
    return change;
}

Json Program(const uint8_t* data, size_t size) {
    std::vector<std::string> keys{""};
    for (uint64_t i = 1; i < kKeys; ++i) {
        std::string key;
        for (int shift = 56; shift >= 0; shift -= 8) key.push_back(char(i >> shift));
        key.push_back('\xff'); keys.push_back(std::move(key));
    }
    Json trace{{"schema", "axiom-public-model-v1"}, {"seed", 0}, {"wal", true}, {"pool", false},
               {"snapshot_count", kSnapshots}, {"keys", Json::array()}, {"operations", Json::array()}};
    for (const auto& key : keys) trace["keys"].push_back(Hex(key));
    const std::array<const char*, 12> kinds{"mutate", "batch", "snapshot", "release", "flush", "compact",
        "reopen", "check", "multiget", "iterator", "catalog", "transaction"};
    for (size_t position = 0; size - position >= kInstructionBytes; position += kInstructionBytes) {
        const auto* cell = data + position;
        const std::string kind = kinds[cell[0] % kinds.size()];
        Json op{{"op", kind}, {"sync", bool(cell[4] & 1)}};
        if (kind == "mutate") op["change"] = Mutation(cell, keys, true);
        else if (kind == "batch") {
            op["changes"] = Json::array();
            for (size_t i = 0; i < 3; ++i) op["changes"].push_back(Mutation(cell, keys, true, i));
        } else if (kind == "snapshot" || kind == "release") op["slot"] = cell[5] % kSnapshots;
        else if (kind == "multiget") {
            op["slot"] = cell[5] % kSnapshots; op["keys"] = Json::array();
            for (size_t i = 0; i < 3; ++i)
                op["keys"].push_back({{"family", i}, {"key", Hex(keys[cell[2] % keys.size()])}});
            op["keys"].push_back(op["keys"][0]);
        } else if (kind == "iterator") {
            auto first = cell[2] % keys.size(), last = cell[3] % keys.size();
            if (first > last) std::swap(first, last);
            op["begin"] = Hex(keys[first]); op["end"] = Hex(keys[last]);
            op["family"] = cell[1] % 3; op["slot"] = cell[5] % kSnapshots;
            op["change"] = Mutation(cell, keys, false);
        } else if (kind == "catalog") op["family"] = 1 + cell[1] % 2;
        else if (kind == "transaction") {
            op["pessimistic"] = bool(cell[4] & 2); op["serializable"] = bool(cell[4] & 4);
            op["abort"] = bool(cell[4] & 8);
            op["changes"] = Json::array({Mutation(cell, keys, false), {{"kind", "save"}},
                Mutation(cell, keys, false, 1), {{"kind", "rollback-save"}}, Mutation(cell, keys, false, 2)});
        }
        trace["operations"].push_back(std::move(op));
        trace["operations"].push_back({{"op", "check"}});
    }
    trace["operations"].push_back({{"op", "check"}});
    trace["operations"].push_back({{"op", "reopen"}});
    return trace;
}
}

extern "C" int LLVMFuzzerInitialize(int*, char***) {
    const auto* configured = std::getenv("AXIOM_API_FUZZ_ROOT");
    if (configured) parent = configured;
    if (parent.empty() || !parent.is_absolute() || !std::filesystem::is_directory(parent)) {
        std::cerr << "Set AXIOM_API_FUZZ_ROOT to an existing absolute artifact directory\n";
        std::exit(2);
    }
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < kInstructionBytes) return 0;
    Artifact artifact;
    size_t completed = 0;
    try {
        const auto trace = Program(data, size); Save(artifact.root / "trace.json", trace);
        { std::ofstream input(artifact.root / "input.bin", std::ios::binary);
          input.write(reinterpret_cast<const char*>(data), size); Require(bool(input), "cannot retain input bytes"); }
        std::vector<std::string> keys;
        for (const auto& key : trace.at("keys")) keys.push_back(Unhex(key));
        Harness harness(artifact.root, true, false, kSnapshots, std::move(keys));
        for (const auto& op : trace.at("operations")) {
            harness.Run(op); ++completed;
        }
        harness.snapshots.clear(); harness.families = {};
        Ok(harness.db->Close()); harness.db.reset();
        static uint64_t programs = 0, operations = 0;
        static std::map<std::string, uint64_t> coverage;
        ++programs; operations += completed;
        for (const auto& [kind, count] : harness.coverage) coverage[kind] += count;
        Save(parent / ("coverage-" + std::to_string(getpid()) + ".json"),
             {{"completed_programs", programs}, {"model_operations", operations}, {"coverage", coverage}});
        artifact.keep = false;
    } catch (const std::exception& error) {
        Save(artifact.root / "failure.json", {{"state", "FAILED"}, {"completed_operations", completed}, {"error", error.what()}});
        std::cerr << "API model failure: " << error.what() << " evidence=" << artifact.root << '\n';
        std::abort();
    }
    return 0;
}
