// Bounded pool-file fixture for the production workload's lifecycle guard.
#include "../workloads/semantic_engine.h"

int main(int argc, char** argv) {
    Require(argc == 2, "fresh fixture root required");
    const auto root = std::filesystem::absolute(argv[1]);
    Require(!std::filesystem::exists(root), "fixture root must be fresh");
    std::filesystem::create_directories(root);
    const auto path = (root / "logical" / "database").string();
    auto settings = SemanticEngine::BuildSettings(path, Json{}, false, 0, true);
    settings.storage_root = (root / "logical").string();
    settings.pool_capacity = 256ull << 20;
    const auto pool = (root / "pool.bin").string();
    axiom::storage::CreatePrewrittenFile(pool, settings.pool_capacity);
    settings.storage = {axiom::storage::Backend::PrewrittenFile, pool};
    settings.resolved.storage = settings.storage;
    const auto rejects = [](const auto& check) {
        bool refused = false;
        try { check(); } catch (const std::exception&) { refused = true; }
        Require(refused, "invalid pool lifecycle was accepted");
    };
    SemanticEngine::CheckStorage(settings, true);
    rejects([&] { SemanticEngine::CheckStorage(settings, false); });
    {
        SemanticEngine db(path, settings, true);
        Check(db.Put("key", "value")); db.Flush(); db.Close();
    }
    SemanticEngine::CheckStorage(settings, false);
    rejects([&] { SemanticEngine::CheckStorage(settings, true); });
    auto sibling = settings; sibling.resolved.data_directory = (root / "logical" / "other").string();
    rejects([&] { SemanticEngine::CheckStorage(sibling, true); });
    auto wrong = settings; --wrong.pool_capacity;
    rejects([&] { SemanticEngine::CheckStorage(wrong, false); });
    SemanticEngine::RequireExisting(settings);
    {
        SemanticEngine db(path, settings, true); std::vector<uint8_t> value;
        Check(db.Get("key", &value)); Require(std::string(value.begin(), value.end()) == "value", "reopen changed data");
        db.Close();
    }
    std::cout << "SEMANTIC STORAGE PASS\n";
}
