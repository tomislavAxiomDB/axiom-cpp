#include "axiom/db.h"
#include "column_family_registry.h"
#include "storage_io.h"

#include <filesystem>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace { thread_local bool fail_barrier = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" int __wrap_fsync(int fd) {
    if (fail_barrier) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_barrier) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}
namespace axiom {
struct WalDurabilityTestPeer {
    static void FailSync(DB& db) {
        db.SetWalDurabilityTestHooks([] { fail_barrier = true; }, {});
    }
};
}
namespace {
namespace fs = std::filesystem;
void Require(bool value, const std::string& why) {
    if (!value) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Options() {
    axiom::Options options;
    // Same bounded correctness profile as the column-family suite.
    options.memory_budget_bytes = 8u << 20; options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
void Value(axiom::DB& db, const char* key, const char* value) {
    std::vector<uint8_t> got; Ok(db.Get({}, key, &got));
    Require(std::string(got.begin(), got.end()) == value, "unrelated data lost");
}
enum class Phase { Intent, Acknowledged, SyncFailure };
void Crash(const fs::path& root, bool pool, Phase phase) {
    fs::create_directories(root);
    const auto directory = (root / "db").string();
    axiom::storage::Options storage;
    if (pool) {
        storage = {axiom::storage::Backend::PrewrittenFile, (root / "pool").string()};
        axiom::storage::CreatePrewrittenFile(storage.path, 128ull << 20);
    }
    const auto options = Options();
    uint32_t dropped_id = 0;
    {
        axiom::storage::Mount mount(directory, storage);
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, directory, &db));
        std::unique_ptr<axiom::ColumnFamilyHandle> family;
        Ok(db->CreateColumnFamily("drop", {}, &family)); dropped_id = family->id();
        axiom::WriteOptions sync; sync.sync = true;
        Ok(db->Put(sync, "anchor", "before")); Ok(db->Put(sync, *family, "key", "old"));
        Ok(db->Close());
    }
    const auto child = fork(); Require(child >= 0, "fork drop crash");
    if (!child) {
        try {
            axiom::storage::Mount mount(directory, storage);
            std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, directory, &db));
            std::unique_ptr<axiom::ColumnFamilyHandle> family;
            Ok(db->GetColumnFamily("drop", &family));
            axiom::WriteOptions sync; sync.sync = true;
            Ok(db->Put(sync, "anchor", "after")); Ok(db->Put(sync, *family, "key", "new"));
            if (phase == Phase::Intent) {
                // Materialize the exact durable state between the intent and
                // its tombstone; _exit leaves the real sync writes in the WAL.
                axiom::ColumnFamilyRegistry registry(directory);
                Ok(registry.Open(false, false));
                registry.Find(dropped_id)->state = axiom::ColumnFamilyRegistry::State::kDropPending;
                Ok(registry.Persist());
            } else {
                if (phase == Phase::SyncFailure) axiom::WalDurabilityTestPeer::FailSync(*db);
                const auto status = db->DropColumnFamily(*family);
                if (phase == Phase::SyncFailure)
                    Require(status.IsIOError(), "failed tombstone sync acknowledged a drop");
                else Ok(status);
            }
            _exit(87);
        } catch (const std::exception& error) {
            std::cerr << "child: " << error.what() << std::endl; _exit(90);
        }
    }
    int status = 0;
    Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 87,
            "drop crash boundary failed");
    axiom::storage::Mount mount(directory, storage);
    for (unsigned reopen = 0; reopen < 2; ++reopen) {
        std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, directory, &db));
        Value(*db, "anchor", "after");
        std::unique_ptr<axiom::ColumnFamilyHandle> family;
        Require(db->GetColumnFamily("drop", &family).IsNotFound(), "dropped family resurrected");
        if (reopen == 0) {
            Ok(db->CreateColumnFamily("replacement", {}, &family));
            Require(family->id() > dropped_id, "drop reused a family id");
            std::vector<uint8_t> got;
            Require(db->Get({}, *family, "key", &got).IsNotFound(), "old family data crossed ids");
        }
        Ok(db->Close());
    }
    axiom::ColumnFamilyRegistry registry(directory); Ok(registry.Open(false, false));
    Require(registry.Find(dropped_id)->state == axiom::ColumnFamilyRegistry::State::kDropped,
            "pending drop was not durably completed");
}
} // namespace
int main() {
    const auto root = fs::temp_directory_path() / ("axiom-family-drop-wal-" + std::to_string(getpid()));
    try {
        for (bool pool : {false, true}) for (auto phase : {Phase::Intent, Phase::Acknowledged, Phase::SyncFailure}) {
            const auto path = root / (std::string(pool ? "pool-" : "directory-") + std::to_string(static_cast<int>(phase)));
            Crash(path, pool, phase); fs::remove_all(path);
        }
        fs::remove_all(root);
        std::cout << "PASS six WAL-backed family-drop crash/error/reopen cases\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
