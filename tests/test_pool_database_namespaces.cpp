#include "axiom/db.h"
#include "db_options.h"
#include "external_run.h"
#include <filesystem>
#include <iostream>
#include <map>
#include <unistd.h>

namespace {
void Require(bool condition, const std::string& why) { if (!condition) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    axiom::Options options;
    options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2;
    options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12; return options;
}
using Files = std::map<std::string, std::pair<uint64_t, uint64_t>>;
Files RootFiles(const std::string& directory) {
    Files files;
    for (const auto& entry : axiom::storage::fs::directory_iterator(directory)) {
        if (!entry.is_regular_file()) continue;
        axiom::ExternalRun::File file; Ok(axiom::ExternalRun::Inspect(entry.path().string(), &file));
        files[entry.path().filename().string()] = {file.bytes, file.checksum};
    }
    return files;
}
void CheckRoot(axiom::Database& db) {
    std::vector<uint8_t> value;
    for (const auto& key : {"anchor", "same", "z"}) {
        Ok(db.Get({}, key, &value)); Require(std::string(value.begin(), value.end()) == "retained-root", "retained root value changed");
    }
    auto cursor = db.NewIterator(); cursor->SeekToFirst(); size_t count = 0;
    for (; cursor->Valid(); cursor->Next()) ++count;
    Ok(cursor->status()); Require(count == 3, "child database escaped into root scan");
}
void Run(const std::string& root) {
    const auto path = root + "/logical", child = path + "/new-workload";
    axiom::storage::Options storage{axiom::storage::Backend::PrewrittenFile, root + "/pool"};
    axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
    auto options = Fixture(); axiom::DatabaseConfig plain;
    Ok(axiom::BuildPublicDatabaseConfig(options, path, &plain)); plain.column_family_key_space = false;
    Files retained;
    {
        axiom::storage::Mount mount(path, storage);
        {
            axiom::Database db(plain);
            for (const auto& key : {"anchor", "same", "z"}) Ok(db.Put({}, key, "retained-root"));
            db.ForceFlush(); CheckRoot(db); db.Shutdown();
        }
        retained = RootFiles(path); Require(!retained.empty(), "no retained root files");
        std::unique_ptr<axiom::DB> db;
        Ok(axiom::DB::Open(options, child, &db));
        for (uint64_t i = 0; i < 1009; ++i) Ok(db->Put({}, std::to_string(i), "child-value"));
        Ok(db->Put({}, "same", "child")); Ok(db->Flush()); Ok(db->CompactRange());
        Ok(db->DeleteRange({}, "", "z")); Ok(db->CompactRange());
        Ok(db->Put({}, "same", "child-after-delete")); Ok(db->Close()); db.reset();
        Require(RootFiles(path) == retained, "child writes/compaction/deletion modified retained root bytes");
    }
    {
        // Reopening the root must skip the child directory during orphan
        // cleanup and route recovery; reopening the child must skip root files.
        axiom::storage::Mount mount(path, storage);
        Require(RootFiles(path) == retained, "pool reopen modified retained root files");
        axiom::Database db(plain); CheckRoot(db);
        std::unique_ptr<axiom::DB> nested;
        options.create_if_missing = false; Ok(axiom::DB::Open(options, child, &nested));
        std::vector<uint8_t> value; Ok(nested->Get({}, "same", &value));
        Require(std::string(value.begin(), value.end()) == "child-after-delete", "root reopen damaged child database");
        Ok(nested->Put({}, "same", "concurrent-child")); Ok(db.Put({}, "same", "retained-root"));
        Ok(nested->Flush()); db.ForceFlush(); CheckRoot(db);
        Ok(nested->Close()); nested.reset(); CheckRoot(db); db.Shutdown();
    }
    Require(!std::filesystem::exists(path), "pool namespace escaped to host storage");
}
}
int main() {
    char pattern[] = "/tmp/axiom-pool-namespaces-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const std::string root(directory);
    try {
        Run(root); std::filesystem::remove_all(root);
        std::cout << "PASS retained root and child database isolation, compaction and recovery\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
