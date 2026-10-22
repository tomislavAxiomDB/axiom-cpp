#include "semantic_engine.h"
#include <unistd.h>

#ifndef AXIOM_WORKLOAD_ROCKSDB
void TestSharedPoolAdapter(const std::string& root) {
    const auto mount_root = root + "/logical", path = mount_root + "/graph";
    auto settings = SemanticEngine::BuildSettings(path, {}, false);
    settings.storage = {axiom::storage::Backend::PrewrittenFile, root + "/pool"};
    settings.storage_root = mount_root; settings.pool_capacity = 256ull << 20;
    settings.resolved.storage = settings.storage;
    axiom::storage::CreatePrewrittenFile(settings.storage.path, settings.pool_capacity);
    auto retained = settings.resolved;
    retained.data_directory = mount_root; retained.column_family_key_space = false;
    // The adapter owns the pool mount; the existing root DB must not become
    // its data directory or be reformatted when creating a workload child.
    {
        axiom::storage::Mount mount(mount_root, settings.storage);
        retained.storage = {};
        axiom::Database db(retained); Check(db.Put({}, "same", "retained"));
        db.ForceFlush(); db.Shutdown();
    }
    SemanticEngine::CheckStorage(settings, true);
    {
        SemanticEngine db(path, settings, true);
        Check(db.Put("same", "child")); db.Flush();
        Require(db.Resources().at("shared_pool_capacity_bytes") == settings.pool_capacity,
                "adapter did not report the actual shared pool");
        db.Close();
    }
    bool refused = false;
    try { SemanticEngine::CheckStorage(settings, true); } catch (const std::exception&) { refused = true; }
    Require(refused, "fresh workload accepted an existing namespace");
    SemanticEngine::CheckStorage(settings, false); SemanticEngine::RequireExisting(settings);
    {
        SemanticEngine db(path, settings, true); std::vector<uint8_t> value;
        Check(db.Get("same", &value)); Require(std::string(value.begin(), value.end()) == "child", "child reopen failed");
        db.Close();
    }
    {
        axiom::storage::Mount mount(mount_root, settings.storage);
        axiom::Database db(retained); std::vector<uint8_t> value;
        Check(db.Get({}, "same", &value)); Require(std::string(value.begin(), value.end()) == "retained", "adapter changed root data");
        db.Shutdown();
    }
    Require(!std::filesystem::exists(mount_root), "adapter escaped the pool namespace");
}
#endif

int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-semantic-adapter-XXXXXX";
    const char* root = mkdtemp(pattern); if (!root || argc != 2) return 1;
    try {
        Json profile; std::ifstream input(argv[1]); input >> profile;
#ifdef AXIOM_WORKLOAD_ROCKSDB
        const char* engine = "rocksdb";
#else
        const char* engine = "axiom";
#endif
        const auto expected = profile.at("engines").at(engine);
        const auto production = SemanticEngine::BuildSettings(std::string(root) + "/never-opened", expected, true, profile.at("raw_capacity_bytes").get<uint64_t>());
        const auto actual = SemanticEngine::Configuration(production);
        if (actual != expected) {
            std::cerr << "production mapping drift: " << Json::diff(expected, actual).dump() << '\n';
            throw std::runtime_error("public workload configuration does not match recorded production profile");
        }
        const auto durable_settings = SemanticEngine::BuildSettings(std::string(root) + "/never-opened-durable",
            expected, true, profile.at("raw_capacity_bytes").get<uint64_t>(), true);
        auto durable_expected = expected;
        durable_expected["wal"] = "on"; durable_expected["transaction_sync"] = true;
        Require(SemanticEngine::Configuration(durable_settings) == durable_expected,
                "durability enablement changed resource settings");
        Require(!std::filesystem::exists(std::string(root) + "/never-opened"), "preflight touched storage");
        const auto path = std::string(root) + "/db";
        auto settings = SemanticEngine::BuildSettings(path, {}, false);
        {
            SemanticEngine db(path, settings, true);
            Check(db.Put("anchor", "old")); Check(db.Put("b", "bounded")); Check(db.Put("z", "outside"));
            auto first = db.BeginTransaction();
            auto competing = db.BeginTransaction();
            std::vector<uint8_t> value;
            Check(first->GetForUpdate("anchor", &value));
            Check(competing->GetForUpdate("anchor", &value));
            Check(first->Put("anchor", "new")); Check(first->Put("empty", ""));
            Check(first->Get("anchor", &value)); Require(std::string(value.begin(), value.end()) == "new", "private writes invisible");
            Check(db.Get("anchor", &value)); Require(std::string(value.begin(), value.end()) == "old", "private writes leaked");
            axiom::ReadOptions bounded; bounded.iterate_lower_bound = "anchor"; bounded.iterate_upper_bound = "z";
            auto cursor = first->NewIterator(bounded); cursor->SeekToLast();
            Require(cursor->Valid() && cursor->key().ToString() == "empty" && cursor->value().empty(), "transaction reverse overlay/bound");
            cursor->Prev(); Require(cursor->Valid() && cursor->key().ToString() == "b", "transaction reverse order");
            cursor.reset(); Check(first->Commit()); first.reset();
            Check(competing->Put("anchor", "conflict"));
            Require(competing->Commit().IsBusy(), "snapshot write conflict committed");
            Check(competing->Rollback()); competing.reset();
            auto remove = db.BeginTransaction(); Check(remove->Delete("b")); Check(remove->Commit()); remove.reset();
            db.Flush();
            const auto resources = db.Resources(); Require(resources.is_object() && !resources.empty(), "missing resources");
            db.Close();
        }
        SemanticEngine::RequireExisting(settings);
        {
            SemanticEngine db(path, settings, true); std::vector<uint8_t> value;
            Check(db.Get("anchor", &value)); Require(std::string(value.begin(), value.end()) == "new", "reopen lost transaction");
            Check(db.Get("empty", &value)); Require(value.empty(), "empty value lost");
            Require(db.Get("b", &value).IsNotFound(), "transaction delete resurrected"); db.Close();
        }
#ifndef AXIOM_WORKLOAD_ROCKSDB
        TestSharedPoolAdapter(root);
#endif
        std::filesystem::remove_all(root);
        std::cout << "PASS semantic adapter, transaction ownership/conflicts and exact production preflight\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
