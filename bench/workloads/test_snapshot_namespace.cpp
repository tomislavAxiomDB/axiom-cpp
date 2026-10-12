#include "snapshot_namespace_engine.h"
#include "external_run.h"
#include <map>
#include <unistd.h>

namespace {
using Files = std::map<std::string, std::pair<uint64_t, uint64_t>>;
Files RootFiles(const std::string& path) {
    Files result;
    for (const auto& entry : axiom::storage::fs::directory_iterator(path)) {
        if (!entry.is_regular_file()) continue;
        axiom::ExternalRun::File file;
        Check(axiom::ExternalRun::Inspect(entry.path().string(), &file));
        result[entry.path().filename().string()] = {file.bytes, file.checksum};
    }
    return result;
}
void Run(const std::string& directory, const Json& profile) {
    const auto root = directory + "/logical", child = root + "/snapshot";
    auto settings = SnapshotNamespaceEngine::BuildSettings(child, 2, 16u << 20, false);
    settings.storage = {axiom::storage::Backend::PrewrittenFile, directory + "/pool"};
    const uint64_t fixture_capacity = 256ull << 20;
    axiom::storage::CreatePrewrittenFile(settings.storage.path, fixture_capacity);
    auto retained = settings;
    retained.data_directory = root; retained.storage = {};
    Files files;
    {
        axiom::storage::Mount mount(root, settings.storage);
        { axiom::Database db(retained); Check(db.Put({}, "same", "root")); db.ForceFlush(); db.Shutdown(); }
        files = RootFiles(root);
        Require(!files.empty(), "retained fixture has no files");
    }
    SnapshotNamespaceEngine::CheckStorage(settings, true);
    {
        SnapshotNamespaceEngine db(child, settings);
        Check(db.Put({}, "same", "old")); db.ForceFlush();
        axiom::ReadOptions read; read.snapshot = db.GetSnapshot();
        Check(db.Put({}, "same", "new")); Check(db.Put({}, "z", "last")); db.ForceFlush();
        auto cursor = db.NewIterator(read); cursor->SeekToLast();
        Require(cursor->Valid() && cursor->key().ToString() == "same" &&
                cursor->value().ToString() == "old", "child snapshot lost its history");
        cursor->Prev(); Check(cursor->status()); Require(!cursor->Valid(), "root data leaked into child");
        cursor.reset(); read.snapshot = {};
        Require(db.Resources().at("shared_pool_capacity_bytes") == fixture_capacity,
                "shared-pool accounting missing");
    }
    bool refused = false;
    try { SnapshotNamespaceEngine::CheckStorage(settings, true); }
    catch (const std::exception&) { refused = true; }
    Require(refused, "fresh check accepted an existing child");
    SnapshotNamespaceEngine::CheckStorage(settings, false);
    SnapshotNamespaceEngine::RequireExisting(settings);
    {
        SnapshotNamespaceEngine db(child, settings); std::vector<uint8_t> value;
        Check(db.Get({}, "same", &value));
        Require(std::string(value.begin(), value.end()) == "new", "child reopen lost data");
    }
    {
        axiom::storage::Mount mount(root, settings.storage);
        Require(RootFiles(root) == files, "child changed retained root files");
        axiom::Database db(retained); std::vector<uint8_t> value;
        Check(db.Get({}, "same", &value));
        Require(std::string(value.begin(), value.end()) == "root", "retained root reopen changed");
    }
    Require(!std::filesystem::exists(root), "pool namespace escaped to filesystem");
    const auto production = SnapshotNamespaceEngine::BuildSettings(child, 16, 608ull << 20, true);
    Require(SnapshotNamespaceEngine::Configuration(production) == profile.at("engines").at("axiom"),
            "namespace adapter changed production settings");
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-snapshot-namespace-XXXXXX";
    const char* root = mkdtemp(pattern); if (!root || argc != 2) return 1;
    try {
        Json profile; std::ifstream input(argv[1]); input >> profile;
        Run(root, profile); std::filesystem::remove_all(root);
        std::cout << "PASS snapshot child isolation, retained bytes, snapshots, reopen and profile\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
