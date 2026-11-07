// Seeded public-API model driver. Shared fixture code is test-only.
#include "support/model_fixture.h"

int main(int argc, char** argv) {
    std::filesystem::path root;
    Json trace, result;
    size_t step = 0;
    try {
        if (argc == 5 && std::string(argv[1]) == "--replay" && std::string(argv[3]) == "--root") {
            std::ifstream input(argv[2]); Require(bool(input), "cannot read trace"); input >> trace; root = argv[4];
        } else if (argc == 10) {
            root = argv[1];
            const auto parse = [](const char* text) {
                size_t end = 0; const auto n = std::stoull(text, &end);
                Require(end == std::string(text).size() && text[0] != '-', "invalid unsigned argument"); return n;
            };
            const auto backend = std::string(argv[8]), durability = std::string(argv[9]);
            Require(backend == "directory" || backend == "pool", "backend must be directory or pool");
            Require(durability == "wal" || durability == "nowal", "durability must be wal or nowal");
            // argv[7] is reserved for an explicit trace format version.
            Require(std::string(argv[7]) == "v1", "trace version must be v1");
            trace = Generate(parse(argv[2]), parse(argv[3]), parse(argv[4]), parse(argv[5]), parse(argv[6]), durability == "wal", backend == "pool");
        } else {
            std::cerr << "usage: test_model_random ROOT SEED OPS KEYS SNAPSHOTS VALUE_BYTES v1 directory|pool wal|nowal\n"
                         "   or: test_model_random --replay TRACE --root ROOT\n"; return 2;
        }
        Require(trace.at("schema") == "axiom-public-model-v1", "unknown trace format");
        Require(!std::filesystem::exists(root), "output root must be fresh");
        std::filesystem::create_directories(root);
        Save(root / "trace.json", trace);
        std::vector<std::string> keys;
        for (const auto& key : trace.at("keys")) keys.push_back(Unhex(key));
        Harness harness(root, trace.at("wal"), trace.at("pool"), trace.at("snapshot_count"), std::move(keys));
        for (const auto& op : trace.at("operations")) {
            harness.Run(op); ++step;
            if (step % 100 == 0) std::cout << "MODEL progress seed=" << trace.at("seed") << " operations=" << step << std::endl;
        }
        harness.snapshots.clear(); harness.families = {}; Ok(harness.db->Close()); harness.db.reset(); harness.mount.reset();
        result = {{"state", "PASS"}, {"seed", trace.at("seed")}, {"operations", step}, {"coverage", harness.coverage},
                  {"scope", "Mixed public-API correctness and graceful reopen; no crash/power-loss or performance claim."}};
        Save(root / "result.json", result);
        std::cout << "MODEL PASS " << result.dump() << std::endl; return 0;
    } catch (const std::exception& error) {
        result = {{"state", "FAILED"}, {"completed_operations", step}, {"error", error.what()}};
        if (trace.contains("operations") && step < trace["operations"].size()) result["operation"] = trace["operations"][step];
        if (!root.empty() && std::filesystem::exists(root / "trace.json")) Save(root / "failure.json", result);
        std::cerr << "MODEL FAILED " << result.dump() << std::endl; return 1;
    }
}
