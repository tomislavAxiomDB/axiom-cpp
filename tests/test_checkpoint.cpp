#include "axiom/db.h"
#include "axiom/checkpoint.h"
#include "storage_io.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct CheckpointTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) {
        db.SetCheckpointTestHook(std::move(hook));
    }
};
}

namespace {
using namespace std::chrono_literals;
using Model = std::map<std::string, std::string>;
void Require(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Existing bounded correctness profile; not a benchmark configuration.
    axiom::Options options;
    options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2;
    options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
void Check(axiom::DB& db, const Model& model,
           const axiom::ColumnFamilyHandle* family = nullptr) {
    const auto& cf = family ? *family : db.DefaultColumnFamily();
    auto cursor = db.NewIterator({}, cf); cursor->SeekToFirst();
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get({}, cf, key, &value));
        Require(std::string(value.begin(), value.end()) == expected,
                "checkpoint point value mismatch");
        Require(cursor->Valid() && cursor->key().ToString() == key &&
                cursor->value().ToString() == expected, "checkpoint iterator mismatch");
        cursor->Next();
    }
    Require(!cursor->Valid(), "checkpoint has extra keys"); Ok(cursor->status());
    cursor->SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        Require(cursor->Valid() && cursor->key().ToString() == it->first &&
                cursor->value().ToString() == it->second, "checkpoint reverse mismatch");
        cursor->Prev();
    }
    Require(!cursor->Valid(), "checkpoint reverse has extra keys"); Ok(cursor->status());
}

void RoundTrip(const std::string& root, bool pool) {
    const auto source = root + "/db", target = root + "/checkpoint";
    std::filesystem::create_directories(root);
    axiom::storage::Options storage;
    if (pool) {
        storage = {axiom::storage::Backend::PrewrittenFile, root + "/pool"};
        axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
    }
    axiom::storage::Mount mount(source, storage);
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, source, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> family;
    Ok(db->CreateColumnFamily("other", {}, &family));
    for (const auto& key : {"a", "b", "c", "d", "e"}) Ok(db->Put({}, key, "old"));
    Ok(db->Put({}, *family, "a", "family-value")); Ok(db->Flush());
    auto historical = db->GetSnapshot();
    Ok(db->Put({}, "", "")); Ok(db->Put({}, "a", "new"));
    Ok(db->Delete({}, "b")); Ok(db->DeleteRange({}, "c", "e"));
    Ok(db->Put({}, "d", "restored"));
    const Model expected{{"", ""}, {"a", "new"}, {"d", "restored"}, {"e", "old"}};
    axiom::CheckpointInfo info;
    Ok(db->CreateCheckpoint(target, &info));
    Require(info.files != 0 && info.copied_bytes != 0, "checkpoint accounting is empty");
    Require(pool ? info.linked_files == 0 : info.linked_files != 0,
            "checkpoint did not use expected filesystem link/copy path");
    Ok(axiom::Checkpoint::Verify(target));
    Ok(db->Put({}, "a", "after capture")); Ok(db->DropColumnFamily(*family));
    historical = {}; Ok(db->CompactRange()); Check(*db, {{"", ""}, {"a", "after capture"}, {"d", "restored"}, {"e", "old"}});
    Ok(db->Close()); db.reset(); family.reset();
    Ok(axiom::Checkpoint::Verify(target));
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, target, &db)); Check(*db, expected);
    Ok(db->GetColumnFamily("other", &family)); Check(*db, {{"a", "family-value"}}, family.get());
    Ok(db->Put({}, "after-open", "writable")); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, target, &db));
    auto extended = expected; extended["after-open"] = "writable"; Check(*db, extended);
    Ok(db->Close());
    if (pool) Require(!std::filesystem::exists(source), "pool checkpoint escaped its backend");
}

void Empty(const std::string& root) {
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->CreateCheckpoint(root + "/checkpoint")); Ok(db->Close()); db.reset();
    Ok(axiom::Checkpoint::Verify(root + "/checkpoint"));
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, root + "/checkpoint", &db)); Check(*db, {}); Ok(db->Close());
}

struct CopyGate {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false;
    void Pause() {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true; changed.notify_all();
        changed.wait(lock, [&] { return released; });
    }
    bool Wait() {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 5s, [&] { return entered; });
    }
    void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true; changed.notify_all();
    }
};
void ConcurrentCopy(const std::string& root) {
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->Put({}, "anchor", "captured")); Ok(db->Flush());
    CopyGate gate;
    axiom::CheckpointTestPeer::Hook(*db, [&](const char* phase) {
        if (std::string_view(phase) == "captured") gate.Pause();
    });
    auto copy = std::async(std::launch::async, [&] {
        return db->CreateCheckpoint(root + "/checkpoint");
    });
    struct ReleaseCopy { CopyGate& gate; ~ReleaseCopy() { gate.Release(); } } release{gate};
    Require(gate.Wait(), "checkpoint did not reach copy pause");
    auto mutations = std::async(std::launch::async, [&] {
        auto status = db->Put({}, "anchor", "newer");
        if (status.ok()) status = db->Put({}, "new", "after capture");
        if (status.ok()) status = db->CompactRange();
        if (status.ok()) status = db->Close();
        return status;
    });
    const bool progressed = mutations.wait_for(5s) == std::future_status::ready;
    gate.Release();
    Ok(mutations.get()); Ok(copy.get());
    Require(progressed, "copy blocked writes, compaction or close");
    db.reset();
    Ok(axiom::Checkpoint::Verify(root + "/checkpoint"));
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, root + "/checkpoint", &db));
    Check(*db, {{"anchor", "captured"}}); Ok(db->Close());
}

void Failures(const std::string& root) {
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db)); Ok(db->Put({}, "a", "value"));
    Require(db->CreateCheckpoint("").IsInvalidArgument(), "empty checkpoint path accepted");
    Require(db->CreateCheckpoint(root + "/db").IsInvalidArgument(), "existing destination accepted");
    axiom::CheckpointTestPeer::Hook(*db, [](const char* phase) {
        if (std::string_view(phase) == "before_commit") throw std::runtime_error("injected copy failure");
    });
    Require(!db->CreateCheckpoint(root + "/failed").ok(), "copy failure was hidden");
    Require(axiom::Checkpoint::Verify(root + "/failed").code() == axiom::Status::Code::kIncomplete,
            "partial checkpoint verified");
    auto existing = options; existing.create_if_missing = false;
    std::unique_ptr<axiom::DB> partial;
    Require(!axiom::DB::Open(existing, root + "/failed", &partial).ok(), "partial checkpoint opened");
    Check(*db, {{"a", "value"}});
    axiom::CheckpointTestPeer::Hook(*db, {});
    Ok(db->CreateCheckpoint(root + "/complete")); Ok(axiom::Checkpoint::Verify(root + "/complete"));
    {
        std::ofstream extra(root + "/complete/unlisted"); extra << "unexpected";
    }
    Require(axiom::Checkpoint::Verify(root + "/complete").IsCorruption(), "unlisted file verified");
    std::filesystem::remove(root + "/complete/unlisted");
    {
        std::fstream registry(root + "/complete/CFREGISTRY", std::ios::in | std::ios::out | std::ios::binary);
        registry.put('!'); Require(bool(registry), "cannot corrupt checkpoint control fixture");
    }
    Require(axiom::Checkpoint::Verify(root + "/complete").IsCorruption(), "corrupt control file verified");
    Ok(db->CreateCheckpoint(root + "/manifest"));
    {
        // The manifest is a private copy: never damage a linked source SST.
        std::fstream manifest(root + "/manifest/CHECKPOINT", std::ios::in | std::ios::out | std::ios::binary);
        manifest.put('!'); Require(bool(manifest), "cannot corrupt checkpoint manifest fixture");
    }
    Require(axiom::Checkpoint::Verify(root + "/manifest").IsCorruption(), "corrupt manifest verified");
    Check(*db, {{"a", "value"}}); Ok(db->Close());
    Require(db->CreateCheckpoint(root + "/closed").code() == axiom::Status::Code::kShutdownInProgress,
            "closed database checkpoint accepted");
    Require(!std::filesystem::exists(root + "/closed"), "closed database created a partial checkpoint");
}
void CrashCases(const std::string& root) {
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->Put({}, "durable", "captured")); Ok(db->Close()); db.reset();
    for (bool committed : {false, true}) {
        const auto target = root + (committed ? "/committed" : "/pending");
        const pid_t child = fork(); Require(child >= 0, "cannot fork checkpoint crash fixture");
        if (child == 0) {
            std::unique_ptr<axiom::DB> writer;
            if (!axiom::DB::Open(options, root + "/db", &writer).ok()) _exit(90);
            setenv(committed ? "AXIOM_CRASH_CHECKPOINT_AFTER_COMMIT" :
                              "AXIOM_CRASH_CHECKPOINT_BEFORE_COMMIT", "1", 1);
            (void)writer->CreateCheckpoint(target); _exit(91);
        }
        int status = 0;
        Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 87,
                "checkpoint crash boundary was not reached");
        auto existing = options; existing.create_if_missing = false;
        if (committed) {
            Ok(axiom::Checkpoint::Verify(target));
            Ok(axiom::DB::Open(existing, target, &db));
            Check(*db, {{"durable", "captured"}}); Ok(db->Close()); db.reset();
        } else {
            Require(!axiom::Checkpoint::Verify(target).ok(), "uncommitted checkpoint verified after crash");
            Require(!axiom::DB::Open(existing, target, &db).ok(), "uncommitted checkpoint opened after crash");
        }
        Ok(axiom::DB::Open(existing, root + "/db", &db));
        Check(*db, {{"durable", "captured"}}); Ok(db->Close()); db.reset();
    }
}

struct Clock final : axiom::Clock {
    std::atomic<uint64_t> now{10000000};
    uint64_t NowMicros() const noexcept override { return now.load(); }
};
void Ttl(const std::string& root) {
    auto clock = std::make_shared<Clock>();
    auto options = Fixture(); options.clock = clock; options.ttl_seconds["default"] = 5;
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->Put({}, "ttl", "original deadline"));
    clock->now = 12000000;
    Ok(db->CreateCheckpoint(root + "/checkpoint")); Ok(db->Close()); db.reset();
    Ok(axiom::Checkpoint::Verify(root + "/checkpoint"));
    clock->now = 14000000;
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, root + "/checkpoint", &db));
    Check(*db, {{"ttl", "original deadline"}});
    clock->now = 15000000;
    Check(*db, {});
    std::vector<uint8_t> value;
    Require(db->Get({}, "ttl", &value).IsNotFound(), "checkpoint restarted TTL at copy time");
    Ok(db->Close());
}

void WalEnabled(const std::string& root) {
    auto options = Fixture(); options.disable_wal = false;
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root + "/db", &db));
    Ok(db->Put({}, "first", "before flush"));
    Ok(db->CreateCheckpoint(root + "/checkpoint"));
    Ok(db->Put({}, "second", "after capture")); Ok(db->Close()); db.reset();
    Ok(axiom::Checkpoint::Verify(root + "/checkpoint"));
    for (const auto& entry : std::filesystem::directory_iterator(root + "/checkpoint"))
        Require(entry.path().extension() != ".wal", "checkpoint depends on a WAL tail");
    options.create_if_missing = false;
    Ok(axiom::DB::Open(options, root + "/checkpoint", &db));
    Check(*db, {{"first", "before flush"}}); Ok(db->Close());
}
}

int main() {
    char pattern[] = "/tmp/axiom-checkpoint-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 1;
    const std::string root(directory);
    try {
        Empty(root + "/empty");
        RoundTrip(root + "/directory", false);
        RoundTrip(root + "/pool", true);
        ConcurrentCopy(root + "/concurrent");
        Failures(root + "/failures");
        CrashCases(root + "/crashes");
        Ttl(root + "/ttl");
        WalEnabled(root + "/wal");
        std::filesystem::remove_all(root);
        std::cout << "PASS checkpoint consistency, lifetime, copy and publication\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
