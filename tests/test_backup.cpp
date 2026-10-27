#include "support/feature_wal_mode.h"
#include "axiom/backup.h"
#include "axiom/db.h"
#include "storage_io.h"
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct BackupTestPeer {
    static void Hook(BackupEngine& engine, std::function<void(const char*)> hook) {
        engine.SetTestHook(std::move(hook));
    }
};
}
namespace {
using namespace std::chrono_literals;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Same bounded correctness profile as test_checkpoint, never a benchmark.
    axiom::Options options;
    options.disable_wal = !axiom::test::feature_wal_enabled; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2;
    options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12; return options;
}
void Check(axiom::DB& db, const Model& model) {
    auto iterator = db.NewIterator(); iterator->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "restored point mismatch");
        Require(iterator->Valid() && iterator->key().ToString() == key && iterator->value().ToString() == expected,
                "restored iterator mismatch");
        iterator->Next();
    }
    Require(!iterator->Valid(), "extra restored key"); Ok(iterator->status());
}
void Restore(axiom::BackupEngine& backup, uint64_t id, const std::string& target, const Model& model) {
    Ok(backup.RestoreDBFromBackup(id, target)); Ok(axiom::Checkpoint::Verify(target));
    auto options = Fixture(); options.create_if_missing = false;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, target, &db)); Check(*db, model);
    Ok(db->Put({}, "private-restore-write", "value")); Ok(db->CompactRange()); Ok(db->Close());
    Ok(backup.VerifyBackup(id));
}
size_t Objects(const std::string& root) {
    return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(root + "/objects"),
                                           std::filesystem::directory_iterator{}));
}
void Incremental(const std::string& root, bool pool) {
    std::filesystem::create_directories(root);
    axiom::storage::Options storage;
    if (pool) {
        storage = {axiom::storage::Backend::PrewrittenFile, root + "/pool"};
        axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
    }
    axiom::storage::Mount mount(root + "/db", storage);
    std::unique_ptr<axiom::DB> db; auto options = Fixture();
    Ok(axiom::DB::Open(options, root + "/db", &db));
    std::unique_ptr<axiom::BackupEngine> backup;
    Ok(axiom::BackupEngine::Open(root + "/repo", &backup));
    axiom::BackupCreateInfo first, second, third;
    Ok(db->Put({}, "a", "old")); Ok(db->Put({}, "b", "remove"));
    Ok(db->Put({}, "c", "range-delete")); Ok(db->Put({}, "z", "survivor"));
    Ok(backup->CreateNewBackup(*db, &first));
    Require(first.backup.id != 0 && first.backup.files && first.copied_bytes && !first.reused_files,
            "first backup accounting");
    const auto objects = Objects(root + "/repo"); Require(objects != 0, "missing immutable objects");
    Ok(backup->CreateNewBackup(*db, &second));
    Require(second.backup.id > first.backup.id && second.reused_files == objects && second.reused_bytes &&
            second.copied_bytes < first.copied_bytes && Objects(root + "/repo") == objects,
            "unchanged immutable files were copied instead of shared");
    for (const auto& entry : std::filesystem::directory_iterator(root + "/repo/objects")) {
        struct stat st{}; Require(::stat(entry.path().c_str(), &st) == 0 && st.st_nlink == 3,
                                  "immutable object not shared by both backups");
    }
    auto snapshot = db->GetSnapshot();
    Ok(db->Put({}, "a", "new")); Ok(db->Delete({}, "b")); Ok(db->DeleteRange({}, "c", "d"));
    Ok(db->Put({}, "", "")); Ok(backup->CreateNewBackup(*db, &third));
    snapshot = {}; Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    backup.reset(); Ok(axiom::BackupEngine::Open(root + "/repo", &backup));
    std::vector<axiom::BackupInfo> list; Ok(backup->GetBackupInfo(&list)); Require(list.size() == 3, "backup enumeration");
    for (const auto& item : list) Ok(backup->VerifyBackup(item.id));
    const Model before{{"a", "old"}, {"b", "remove"}, {"c", "range-delete"}, {"z", "survivor"}};
    Restore(*backup, first.backup.id, root + "/restore1", before);
    Restore(*backup, second.backup.id, root + "/restore2", before);
    Restore(*backup, third.backup.id, root + "/restore3", {{"", ""}, {"a", "new"}, {"z", "survivor"}});
    Require(backup->RestoreDBFromBackup(first.backup.id, root + "/restore1").IsInvalidArgument(), "restore overwrote existing DB");
    Require(backup->RestoreDBFromBackup(first.backup.id, root + "/repo/unsafe").IsInvalidArgument(), "restore entered repository");
    Ok(backup->DeleteBackup(third.backup.id)); Ok(backup->GarbageCollect());
    Ok(backup->VerifyBackup(first.backup.id)); Ok(backup->VerifyBackup(second.backup.id));
    options.create_if_missing = false; Ok(axiom::DB::Open(options, root + "/db", &db));
    axiom::BackupCreateInfo fourth; Ok(backup->CreateNewBackup(*db, &fourth));
    Require(fourth.backup.id > third.backup.id, "deleted backup id recycled"); Ok(db->Close());
    Ok(backup->DeleteBackup(first.backup.id)); Ok(backup->DeleteBackup(second.backup.id));
    Ok(backup->DeleteBackup(fourth.backup.id)); Ok(backup->GarbageCollect());
    Require(Objects(root + "/repo") == 0, "unreferenced backup objects leaked");
}
void Concurrent(const std::string& root) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(), root + "/db", &db));
    Ok(db->Put({}, "anchor", "captured"));
    std::unique_ptr<axiom::BackupEngine> backup, other;
    Ok(axiom::BackupEngine::Open(root + "/repo", &backup));
    Ok(axiom::BackupEngine::Open(root + "/repo", &other));
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    axiom::BackupTestPeer::Hook(*backup, [&](const char* phase) {
        if (std::string(phase) == "captured") { entered.set_value(); released.wait(); }
    });
    axiom::BackupCreateInfo info;
    auto copying = std::async(std::launch::async, [&] { return backup->CreateNewBackup(*db, &info); });
    // Release on all paths before any asynchronous future is destroyed.
    struct Release { std::promise<void>& signal; ~Release() { try { signal.set_value(); } catch (...) {} } } cleanup{release};
    Require(entered.get_future().wait_for(5s) == std::future_status::ready, "backup did not reach capture barrier");
    std::vector<axiom::BackupInfo> list;
    Require(other->GetBackupInfo(&list).IsBusy(), "repository admitted competing instance");
    auto writing = std::async(std::launch::async, [&] {
        auto status = db->Put({}, "anchor", "later");
        if (status.ok()) status = db->CompactRange();
        if (status.ok()) status = db->Close();
        return status;
    });
    const bool progressed = writing.wait_for(5s) == std::future_status::ready;
    release.set_value(); Ok(writing.get()); Ok(copying.get());
    Require(progressed, "backup copying blocked writes, compaction or close");
    Restore(*backup, info.backup.id, root + "/restored", {{"anchor", "captured"}});
}
void Failures(const std::string& root) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(), root + "/db", &db));
    Ok(db->Put({}, "anchor", "value"));
    std::unique_ptr<axiom::BackupEngine> invalid;
    Require(axiom::BackupEngine::Open(root + "/db", &invalid).IsInvalidArgument(), "database accepted as backup repository");
    Require(!std::filesystem::exists(root + "/db/LOCK"), "invalid repository open modified database directory");
    std::unique_ptr<axiom::BackupEngine> backup; Ok(axiom::BackupEngine::Open(root + "/repo", &backup));
    axiom::BackupTestPeer::Hook(*backup, [](const char* phase) {
        if (std::string(phase) == "before_publish") throw std::runtime_error("injected backup publication failure");
    });
    Require(!backup->CreateNewBackup(*db).ok(), "backup failure hidden");
    std::vector<axiom::BackupInfo> list; Ok(backup->GetBackupInfo(&list)); Require(list.empty(), "partial backup published");
    Ok(backup->GarbageCollect()); Require(Objects(root + "/repo") == 0, "failed backup leaked objects after GC");
    axiom::BackupTestPeer::Hook(*backup, {});
    axiom::BackupCreateInfo info; Ok(backup->CreateNewBackup(*db, &info));
    const auto directory = root + "/repo/backups/" + std::to_string(info.backup.id);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) if (entry.path().extension() == ".sst") {
        std::fstream file(entry.path(), std::ios::in | std::ios::out | std::ios::binary);
        char byte = 0; file.get(byte); file.seekp(0); file.put(static_cast<char>(byte ^ 1));
        Require(bool(file), "cannot corrupt backup fixture"); break;
    }
    Require(backup->VerifyBackup(info.backup.id).IsCorruption(), "corrupt backup verified");
    Require(backup->RestoreDBFromBackup(info.backup.id, root + "/failed-restore").IsCorruption(), "corrupt backup restored");
    Require(axiom::Checkpoint::Verify(root + "/failed-restore").code() == axiom::Status::Code::kIncomplete,
            "failed restore was sealed");
    Check(*db, {{"anchor", "value"}}); // Source must not share repository inode.
    Require(backup->CreateNewBackup(*db).IsCorruption(), "corrupt shared object reused");
    {
        std::fstream manifest(directory + "/CHECKPOINT", std::ios::in | std::ios::out | std::ios::binary);
        manifest.put('!');
    }
    const auto count = Objects(root + "/repo");
    Require(backup->GarbageCollect().IsCorruption() && Objects(root + "/repo") == count,
            "GC ignored corrupt manifest");
    Ok(db->Close());
}
void Crashes(const std::string& root) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(), root + "/db", &db));
    Ok(db->Put({}, "anchor", "value")); Ok(db->Close()); db.reset();
    for (const bool committed : {false, true}) {
        const auto repository = root + (committed ? "/committed" : "/pending");
        const pid_t child = fork(); Require(child >= 0, "cannot fork backup crash fixture");
        if (!child) {
            std::unique_ptr<axiom::DB> source;
            std::unique_ptr<axiom::BackupEngine> backup;
            if (!axiom::DB::Open(Fixture(), root + "/db", &source).ok() ||
                !axiom::BackupEngine::Open(repository, &backup).ok()) _exit(90);
            axiom::BackupTestPeer::Hook(*backup, [=](const char* phase) {
                if (std::string(phase) == (committed ? "published" : "before_publish")) _exit(87);
            });
            (void)backup->CreateNewBackup(*source); _exit(91);
        }
        int status = 0; Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 87,
                                "backup crash boundary not reached");
        std::unique_ptr<axiom::BackupEngine> backup; Ok(axiom::BackupEngine::Open(repository, &backup));
        std::vector<axiom::BackupInfo> list; Ok(backup->GetBackupInfo(&list));
        Require(list.size() == (committed ? 1u : 0u), "wrong publication state after crash");
        if (committed) Restore(*backup, list.front().id, root + "/restored", {{"anchor", "value"}});
        Ok(backup->GarbageCollect());
        if (!committed) Require(Objects(repository) == 0, "abandoned backup objects survived GC");
    }
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    char pattern[] = "/tmp/axiom-backup-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const std::string root(directory);
    try {
        Incremental(root + "/directory", false); Incremental(root + "/pool", true);
        Concurrent(root + "/concurrent"); Failures(root + "/failures"); Crashes(root + "/crashes");
        std::filesystem::remove_all(root);
        std::cout << "PASS incremental backup, restore, lifetime, corruption and publication\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
