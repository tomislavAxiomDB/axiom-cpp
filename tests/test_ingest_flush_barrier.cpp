#include "axiom/db.h"
#include "axiom/sst_file_writer.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct IngestTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) { db.SetIngestTestHook(std::move(hook)); }
};
}
namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace std::chrono_literals;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& why) { if (!condition) throw std::runtime_error(why); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
struct Gate {
    std::promise<void> entered_promise, release_promise;
    std::shared_future<void> entered = entered_promise.get_future().share();
    std::shared_future<void> released = release_promise.get_future().share();
    std::atomic<bool> claimed{false}, done{false};
    void Hold() {
        if (claimed.exchange(true)) return;
        entered_promise.set_value(); released.wait();
    }
    void Release() { if (!done.exchange(true)) release_promise.set_value(); }
};
struct Holds;
std::atomic<Holds*> active_holds{nullptr};
struct Holds {
    std::string prefix;
    unsigned slots;
    bool hold_later;
    Gate old, later;
    Holds(const fs::path& db, unsigned k, bool second = false)
        : prefix(db.string() + "/"), slots(k), hold_later(second) {
        Require(active_holds.exchange(this) == nullptr, "overlapping sync fixtures");
    }
    ~Holds() { Release(); active_holds.store(nullptr); }
    void Release() { old.Release(); later.Release(); }
    void OnSync(int fd) {
        char proc[64], path[4096];
        std::snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
        const ssize_t count = readlink(proc, path, sizeof(path));
        if (count <= 0 || static_cast<size_t>(count) == sizeof(path)) return;
        const std::string_view name(path, static_cast<size_t>(count));
        if (name.size() < prefix.size() || name.compare(0, prefix.size(), prefix) != 0 ||
            name.size() < 4 || name.compare(name.size() - 4, 4, ".sst") != 0) return;
        const auto file = name.substr(prefix.size());
        if (file.find('/') != std::string_view::npos || file.size() < 7 || file.compare(0, 7, "bucket-") != 0) return;
        unsigned bucket = 0;
        for (size_t i = 7; i < file.size(); ++i) {
            if (file[i] < '0' || file[i] > '9') break;
            bucket = bucket * 10u + static_cast<unsigned>(file[i] - '0');
        }
        // Initial range batch owns G0; ingest owns G1; later writers own G2.
        // Compaction destinations and private staging/source/WAL syncs cannot
        // satisfy either hold. Tiny fixture SSTs each have one final fsync.
        if (bucket < slots) old.Hold();
        else if (hold_later && bucket >= 2 * slots && bucket < 3 * slots) later.Hold();
    }
};
struct ReleaseHolds { Holds& holds; ~ReleaseHolds() { holds.Release(); } };
Options Fixture(bool wal, unsigned slots = 2) {
    // Isolated correctness geometry, not a benchmark setting change.
    Options options; options.disable_wal = !wal; options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10; options.memtable_shards = 2;
    options.adaptive_memtable_shards = false; options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = slots; options.k_general = 2; options.routing_bits = 12;
    return options;
}
void Bundle(const fs::path& path) {
    fs::create_directories(path.parent_path());
    unsigned at = 0;
    Ok(SstFileWriter::Write({}, path.string(), [&](auto* record, bool* end) {
        if (at == 3) { *end = true; return Status{}; }
        if (at == 0) { record->key = "m"; record->value = "imported"; }
        if (at == 1) {
            record->type = SstFileWriter::Record::Type::kDeleteRange;
            record->key = "n"; record->value = "t";
        }
        if (at == 2) {
            record->type = SstFileWriter::Record::Type::kPut;
            record->key = "q"; record->value = "inside-range";
        }
        ++at; return Status{};
    }));
}
const Model initial{{"m", "old-m"}, {"n", "old-n"}, {"q", "old-q"}, {"r", "old-r"}, {"z", "untouched"}};
const Model imported{{"m", "imported"}, {"q", "inside-range"}, {"z", "untouched"}};
void OldBatch(DB& db) {
    WriteBatch batch;
    Ok(batch.DeleteRange("a", "b")); // Forces atomic private-set publication.
    for (const auto& [key, value] : initial) Ok(batch.Put(key, value));
    Ok(db.Write({}, batch));
}
void Check(DB& db, const Model& model, const ReadOptions& read = {}) {
    auto cursor = db.NewIterator(read); cursor->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "point visibility differs");
        Require(cursor->Valid() && cursor->key().ToString() == key && cursor->value().ToString() == expected,
                "iterator visibility differs"); cursor->Next();
    }
    Require(!cursor->Valid(), "extra key after ingestion"); Ok(cursor->status());
}
void WalProgress(const fs::path& root, unsigned slots, bool rollback = false, bool crash = false) {
    Bundle(root / "source"); const auto path = root / "db";
    Holds holds(path, slots);
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(true, slots), path.string(), &db));
    std::future<Status> ingest, writer;
    ReleaseHolds release{holds}; // Releases before futures and DB destructors.
    OldBatch(*db);
    Require(holds.old.entered.wait_for(5s) == std::future_status::ready, "old SST flush did not reach sync hold");
    ReadOptions old; old.snapshot = db->GetSnapshot();
    if (rollback) IngestTestPeer::Hook(*db, [](const char* phase) {
        if (std::string_view(phase) == "before_durability") throw std::runtime_error("injected ingest rollback");
    });
    ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile((root / "source").string()); });
    Require(ingest.wait_for(5s) == std::future_status::ready,
            "WAL-backed ingest waited for the held predecessor SST flush");
    const auto status = ingest.get();
    if (rollback) Require(status.IsCorruption(), "precommit failure did not roll back"); else Ok(status);
    IngestTestPeer::Hook(*db, {});
    Require(!holds.old.done.load(), "predecessor hold was released before progress assertion");
    Check(*db, rollback ? initial : imported); Check(*db, initial, old);
    if (crash) _exit(0); // Old SST has not crossed its durable boundary.
    writer = std::async(std::launch::async, [&] { return db->Put({}, "a-outside", "later"); });
    Require(writer.wait_for(5s) == std::future_status::ready, "outside write waited for predecessor SST");
    Ok(writer.get());
    auto expected = rollback ? initial : imported; expected["a-outside"] = "later";
    Check(*db, expected); Check(*db, initial, old);
    holds.old.Release(); Ok(db->Flush()); Ok(db->CompactRange());
    Check(*db, expected); Check(*db, initial, old); old = {};
    Ok(db->Close()); db.reset();
    Ok(DB::Open(Fixture(true, slots), path.string(), &db)); Check(*db, expected); Ok(db->Close());
}
void NoWalBoundary(const fs::path& root) {
    Bundle(root / "source"); const auto path = root / "db";
    Holds holds(path, 2, true);
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(false), path.string(), &db));
    std::future<Status> ingest, writer;
    ReleaseHolds release{holds};
    OldBatch(*db);
    Require(holds.old.entered.wait_for(5s) == std::future_status::ready, "WAL-off predecessor was not held");
    auto reached = std::make_shared<std::promise<void>>(); auto before_durability = reached->get_future();
    IngestTestPeer::Hook(*db, [reached](const char* phase) {
        if (std::string_view(phase) == "before_durability") reached->set_value();
    });
    ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile((root / "source").string()); });
    Require(before_durability.wait_for(5s) == std::future_status::ready, "WAL-off staging waited for old SST");
    Require(ingest.wait_for(100ms) != std::future_status::ready, "WAL-off import committed before prior data was durable");
    writer = std::async(std::launch::async, [&] {
        WriteBatch later; Ok(later.DeleteRange("x", "y")); Ok(later.Put("z", "later"));
        return db->Write({}, later);
    });
    holds.old.Release();
    Require(writer.wait_for(5s) == std::future_status::ready, "later batch could not acquire ordinary immutable capacity");
    Ok(writer.get());
    Require(holds.later.entered.wait_for(5s) == std::future_status::ready, "later generation SST was not held");
    Require(ingest.wait_for(5s) == std::future_status::ready, "WAL-off ingest drained a later generation");
    Ok(ingest.get()); IngestTestPeer::Hook(*db, {});
    auto expected = imported; expected["z"] = "later"; Check(*db, expected);
    holds.later.Release(); Ok(db->Flush()); Ok(db->CompactRange()); Ok(db->Close()); db.reset();
    Ok(DB::Open(Fixture(false), path.string(), &db)); Check(*db, expected); Ok(db->Close());
}
void CrashWithOldMemory(const fs::path& root) {
    const std::string child_root = root.string();
    const auto child = fork(); Require(child >= 0, "fork failed");
    if (!child) {
        // Earlier fixtures have initialized process-global I/O workers. Exec
        // gives this crash arm its own workers rather than inheriting an
        // initialized pool whose threads disappeared across fork.
        execl("/proc/self/exe", "test_ingest_flush_barrier", "--crash-child",
              child_root.c_str(), static_cast<char*>(nullptr));
        _exit(98);
    }
    int status = 0;
    Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "crash fixture did not publish import while old SST was held");
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(true), (root / "db").string(), &db));
    Check(*db, imported); Ok(db->CompactRange()); Check(*db, imported); Ok(db->Close());
}
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
    if (auto* holds = active_holds.load(std::memory_order_acquire)) holds->OnSync(fd);
    return __real_fsync(fd);
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--crash-child") {
        try { WalProgress(fs::path(argv[2]), 2, false, true); }
        catch (const std::exception& error) { std::cerr << "FAIL crash child: " << error.what() << '\n'; return 96; }
        return 97;
    }
    char pattern[] = "/tmp/axiom-ingest-flush-barrier-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        WalProgress(root / "wal", 2);
        if (argc == 1 || std::string_view(argv[1]) != "--wal-progress-only") {
            WalProgress(root / "partial-four-slots", 4);
            WalProgress(root / "rollback", 2, true);
            NoWalBoundary(root / "nowal");
            CrashWithOldMemory(root / "crash");
        }
        fs::remove_all(root);
        std::cout << "PASS ingest durability without global SST drain\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
