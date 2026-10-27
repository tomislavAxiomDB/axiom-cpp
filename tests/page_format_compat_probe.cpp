// Built against both preserved pre-checksum and candidate sources by the
// compatibility runner. Uses only the pre-existing public/engine interfaces.
#include "axiom/db.h"
#include "db_options.h"
#include "external_run.h"
#include <iostream>
#include <nlohmann/json.hpp>
namespace {
void Ok(const axiom::Status& s) { if (!s.ok()) throw std::runtime_error(s.ToString()); }
axiom::Options Fixture() {
    axiom::Options o; o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 4; o.k_general = 4; o.routing_bits = 12;
    return o;
}
template<class Db> void Check(Db& db, bool upgraded) {
    for (const auto& key : {"first", "second", "third"}) {
        if (std::string(key) == "third" && !upgraded) continue;
        std::vector<uint8_t> value; Ok(db.Get({}, key, &value));
        const std::string expected = std::string(key) == "first" ? std::string(12000, 'a') : key;
        if (std::string(value.begin(), value.end()) != expected) throw std::runtime_error("compatibility value mismatch");
    }
    auto it = db.NewIterator(); it->SeekToFirst();
    for (const auto& key : {"first", "second", "third"}) {
        if (std::string(key) == "third" && !upgraded) continue;
        if (!it->Valid() || it->key().ToString() != key) throw std::runtime_error("compatibility iterator mismatch");
        it->Next();
    }
    if (it->Valid()) throw std::runtime_error("compatibility extra record");
    Ok(it->status());
}
template<class Db> void Work(Db& db, const std::string& mode) {
    if (mode == "create") { Ok(db.Put({}, "first", std::string(12000, 'a'))); Ok(db.Put({}, "second", "second")); }
    else Check(db, mode == "verify-upgraded");
    if (mode == "upgrade") Ok(db.Put({}, "third", "third"));
}
}
int main(int argc, char** argv) {
    if (argc != 5) return 2;
    const std::string mode = argv[1], kind = argv[2], path = argv[3], pool = argv[4];
    try {
        std::unique_ptr<axiom::storage::Mount> mount;
        if (pool != "-") {
            if (mode == "create") axiom::storage::CreatePrewrittenFile(pool, 256ull << 20);
            mount = std::make_unique<axiom::storage::Mount>(path,
                axiom::storage::Options{axiom::storage::Backend::PrewrittenFile, pool});
        }
        if (mode == "inventory") {
            nlohmann::json result;
            for (const auto& entry : axiom::storage::fs::directory_iterator(path)) {
                if (!entry.is_regular_file()) continue;
                axiom::ExternalRun::File file; Ok(axiom::ExternalRun::Inspect(entry.path().string(), &file));
                result[file.name] = {file.bytes, file.checksum};
            }
            std::cout << result.dump() << '\n'; return 0;
        }
        const auto options = Fixture();
        if (kind == "public") {
            std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
            Work(*db, mode); Ok(db->Close());
        } else {
            axiom::DatabaseConfig c; Ok(axiom::BuildPublicDatabaseConfig(options, path, &c)); c.column_family_key_space = false;
            axiom::Database db(c); Work(db, mode); db.Shutdown();
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << "REFUSED " << e.what() << '\n'; return 1; }
}
