#include "axiom/backup.h"
#include "axiom/db.h"
#include "db_options.h"
#include "storage_io.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static bool AbortOnInvariantViolation(DB& db) {
        return db.NativeForTesting()->shutdown_io_.abort_on_invariant_violation();
    }
};
}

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
std::string Read(const std::string& path) {
    axiom::storage::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const std::string& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc); file << bytes; Require(bool(file), "cannot write fixture");
}
void RoundTrip(const std::string& root, bool pool) {
    std::filesystem::create_directories(root);
    axiom::storage::Options storage;
    if (pool) {
        storage = {axiom::storage::Backend::PrewrittenFile, root + "/pool"};
        axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
    }
    axiom::storage::Mount mount(root + "/db", storage);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Require(!options.abort_on_invariant_violation, "public invariant policy default is not false");
    axiom::DatabaseConfig mapped;
    Require(!mapped.abort_on_invariant_violation, "native invariant policy default is not false");
    Ok(axiom::BuildPublicDatabaseConfig(options, root + "/db", &mapped));
    Require(!mapped.abort_on_invariant_violation, "default invariant policy mapping changed");
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Require(!axiom::ShutdownTestPeer::AbortOnInvariantViolation(*db), "default policy was not bound to native owner");
    Ok(db->Put({}, "anchor", "value"));
    const auto identity = Read(root + "/db/IDENTITY");
    Require(identity.size() == 33, "database identity was not persisted");
    axiom::Options loaded;
    Ok(axiom::LoadOptions(root + "/db", &loaded));
    Require(!loaded.abort_on_invariant_violation, "loading options enabled invariant abort");
    loaded.abort_on_invariant_violation = true;
    Ok(axiom::LoadOptions(root + "/db", &loaded));
    Require(loaded.abort_on_invariant_violation, "loading options replaced runtime invariant policy");
    Require(loaded.memory_budget_bytes == options.memory_budget_bytes && loaded.memtable_bytes == options.memtable_bytes &&
            loaded.memtable_shards == 2 && !loaded.adaptive_memtable_shards && loaded.disable_wal &&
            loaded.flush_threads == 2 && loaded.compaction_threads == 2 && loaded.routing_bits == 12 &&
            loaded.k_l0 == 2 && loaded.k_general == 2, "recorded configuration changed");
    Ok(db->CreateCheckpoint(root + "/checkpoint"));
    Ok(axiom::LoadOptions(root + "/checkpoint", &loaded));
    Require(loaded.memory_budget_bytes == options.memory_budget_bytes && loaded.abort_on_invariant_violation,
            "checkpoint lost options or replaced runtime policy");
    std::unique_ptr<axiom::BackupEngine> backup; Ok(axiom::BackupEngine::Open(root + "/repo", &backup));
    axiom::BackupCreateInfo info; Ok(backup->CreateNewBackup(*db, &info));
    Ok(backup->RestoreDBFromBackup(info.backup.id, root + "/restored"));
    Ok(axiom::LoadOptions(root + "/restored", &loaded));
    Require(loaded.routing_bits == options.routing_bits && loaded.abort_on_invariant_violation,
            "backup lost options or replaced runtime policy");
    Ok(db->Close()); db.reset();
    const auto before = Read(root + "/db/CURRENT_OPTIONS");
    for (unsigned which = 0; which < 3; ++which) {
        auto incompatible = options;
        if (which == 0) ++incompatible.k_l0;
        if (which == 1) ++incompatible.k_general;
        if (which == 2) ++incompatible.l0_generations;
        const auto status = axiom::DB::Open(incompatible, root + "/db", &db);
        Require(status.IsInvalidArgument() && status.message().find("incompatible persisted option") != std::string::npos,
                "incompatible reopen did not fail before engine startup");
        Require(!db && Read(root + "/db/CURRENT_OPTIONS") == before, "failed reopen changed options");
    }
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Require(Read(root + "/db/IDENTITY") == identity, "database identity changed on reopen");
    std::vector<uint8_t> value; Ok(db->Get({}, "anchor", &value)); Ok(db->Close()); db.reset();
    const auto unchanged = Read(root + "/db/CURRENT_OPTIONS");
    options.abort_on_invariant_violation = true;
    Ok(axiom::BuildPublicDatabaseConfig(options, root + "/db", &mapped));
    Require(mapped.abort_on_invariant_violation, "explicit invariant policy mapping was dropped");
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Require(axiom::ShutdownTestPeer::AbortOnInvariantViolation(*db), "explicit policy was not bound to native owner");
    Ok(db->Close()); db.reset();
    Require(Read(root + "/db/CURRENT_OPTIONS") == unchanged, "runtime invariant policy created an options version");
    const auto filename = unchanged.substr(0, unchanged.size() - 1);
    Require(Read(root + "/db/" + filename).find("abort_on_invariant_violation") == std::string::npos,
            "runtime invariant policy was persisted");
    loaded.abort_on_invariant_violation = false;
    Ok(axiom::LoadOptions(root + "/db", &loaded));
    Require(!loaded.abort_on_invariant_violation, "loading options inherited prior owner's runtime policy");
    if (pool) Require(!std::filesystem::exists(root + "/db"), "options escaped storage mount");
}
void Failures(const std::string& root) {
    const auto path = root + "/db";
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, path, &db)); Ok(db->Close()); db.reset();
    const auto current = Read(path + "/CURRENT_OPTIONS");
    const auto filename = current.substr(0, current.size() - 1);
    const auto original = Read(path + "/" + filename);
    for (const auto& corrupt : {std::string("../outside\n"), std::string("OPTIONS-999999\n"), std::string("OPTIONS-1")}) {
        Write(path + "/CURRENT_OPTIONS", corrupt);
        Require(axiom::DB::Open(options, path, &db).IsCorruption() && !db, "invalid options pointer accepted");
    }
    Write(path + "/CURRENT_OPTIONS", current);
    Write(path + "/" + filename, original.substr(0, original.size() / 2));
    Require(axiom::DB::Open(options, path, &db).IsCorruption(), "truncated options accepted");
    auto changed = original;
    const auto key = changed.find("\"k_l0\": 2"); Require(key != std::string::npos, "fixture options missing geometry");
    changed[key + std::string("\"k_l0\": ").size()] = '3';
    Write(path + "/" + filename, changed);
    Require(axiom::DB::Open(options, path, &db).IsCorruption(), "options checksum change ignored");
    Write(path + "/" + filename, original);
    std::filesystem::remove(path + "/CURRENT_OPTIONS");
    Require(axiom::DB::Open(options, path, &db).IsCorruption(), "missing options pointer silently adopted");
    Write(path + "/CURRENT_OPTIONS", current);
    // Existing databases without any options records remain readable and are
    // adopted only after their original persisted layout has been checked.
    std::filesystem::remove(path + "/CURRENT_OPTIONS"); std::filesystem::remove(path + "/" + filename);
    Ok(axiom::DB::Open(options, path, &db)); Ok(db->Close()); db.reset();
    Write(path + "/IDENTITY", "broken identity\n");
    Require(axiom::DB::Open(options, path, &db).IsCorruption(), "corrupt identity replaced");
}
int Tool(const std::string& executable, const std::vector<std::string>& args) {
    const auto child = fork(); Require(child >= 0, "cannot fork tool fixture");
    if (!child) {
        std::vector<char*> argv; argv.push_back(const_cast<char*>(executable.c_str()));
        for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr); execv(executable.c_str(), argv.data()); _exit(127);
    }
    int status = 0; Require(waitpid(child, &status, 0) == child && WIFEXITED(status), "tool did not exit normally");
    return WEXITSTATUS(status);
}
void ToolRoundTrip(const std::string& root, const std::string& executable) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(), root + "/db", &db));
    Ok(db->Put({}, "cli", "roundtrip")); Ok(db->Close()); db.reset();
    Require(Tool(executable, {"backup", root + "/db", root + "/repo"}) == 0, "tool backup failed");
    Require(Tool(executable, {"list-backups", root + "/repo"}) == 0, "tool list failed");
    Require(Tool(executable, {"verify-backup", root + "/repo", "1"}) == 0, "tool verification failed");
    Require(Tool(executable, {"restore", root + "/repo", "1", root + "/restored"}) == 0, "tool restore failed");
    axiom::Options loaded; Ok(axiom::LoadOptions(root + "/restored", &loaded));
    Require(loaded.k_l0 == 2 && loaded.memory_budget_bytes == (8u << 20) && loaded.disable_wal,
            "tool changed persisted configuration");
    Ok(axiom::DB::Open(loaded, root + "/restored", &db));
    std::vector<uint8_t> value; Ok(db->Get({}, "cli", &value));
    Require(std::string(value.begin(), value.end()) == "roundtrip", "tool restore value mismatch"); Ok(db->Close()); db.reset();
    Require(Tool(executable, {"restore", root + "/repo", "1", root + "/restored"}) != 0, "tool overwrote restore");
    Require(Tool(executable, {"verify-backup", root + "/repo", "1junk"}) != 0, "tool accepted invalid id");
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-options-XXXXXX";
    const char* path = mkdtemp(pattern); if (!path || argc != 2) return 1;
    const std::string root(path);
    try {
        RoundTrip(root + "/directory", false); RoundTrip(root + "/pool", true);
        Failures(root + "/failures"); ToolRoundTrip(root + "/tool", argv[1]);
        std::filesystem::remove_all(root); std::cout << "PASS persisted options and administrative backup/restore\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
