#include "sessions.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <sys/wait.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace { thread_local bool refuse_directory_sync = false; }
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
    struct stat info{};
    if (refuse_directory_sync && ::fstat(fd, &info) == 0 && S_ISDIR(info.st_mode)) {
        errno = EIO; return -1;
    }
    return __real_fsync(fd);
}

namespace axiom::server {
struct SessionStoreTestPeer {
    static Status Open(DB& db, const std::string& path, SessionConfig config,
                       std::unique_ptr<SessionStore>* output, SessionStore::Clock clock,
                       std::function<void(std::string_view)> hook = {}) {
        return SessionStore::OpenImpl(db, path, config, output, std::move(clock), std::move(hook));
    }
};
}

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace axiom::server;
using namespace std::chrono_literals;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
Options Fixture() {
    // Exact existing session correctness geometry, never benchmark settings.
    Options result;
    result.memory_budget_bytes = 8u << 20; result.memtable_bytes = 256u << 10;
    result.memtable_shards = 2; result.adaptive_memtable_shards = false;
    result.flush_threads = result.compaction_threads = 2;
    result.k_l0 = result.k_general = 2; result.routing_bits = 12;
    return result;
}
SessionConfig Limits() { return {4, 2, 16u << 10, 10000}; }
constexpr uint64_t kNow = 100000;
struct Database {
    fs::path path;
    std::atomic<uint64_t> now{kNow};
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    explicit Database(fs::path directory, std::function<void(std::string_view)> hook = {})
        : path(std::move(directory)) { Open(std::move(hook)); }
    void Open(std::function<void(std::string_view)> hook = {}) {
        Ok(DB::Open(Fixture(), path.string(), &db));
        Ok(SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store,
            [this] { return now.load(); }, std::move(hook)));
    }
    void Close() { store.reset(); Ok(db->Close()); db.reset(); }
    void Reopen() { Close(); Open(); }
    SessionInfo Session(const std::string& principal = "alice") {
        SessionInfo session; Ok(store->Create(principal, 10000, &session)); return session;
    }
    uint32_t Id(const std::string& name) {
        std::unique_ptr<ColumnFamilyHandle> handle; Ok(db->GetColumnFamily(name, &handle)); return handle->id();
    }
    bool Exists(const std::string& name) {
        std::unique_ptr<ColumnFamilyHandle> handle;
        const auto status = db->GetColumnFamily(name, &handle);
        Require(status.ok() || status.IsNotFound(), status.ToString()); return status.ok();
    }
};

Status NamespaceCall(Database& db, const SessionInfo& session, uint64_t number,
                     NamespaceOperation operation, std::string_view name, SessionResult* result,
                     uint32_t expected_id = 0, uint64_t ttl = 0, std::string_view principal = "alice") {
    return db.store->ExecuteNamespace(principal, session.id, number, operation, name, expected_id, ttl, result);
}

void OrderingAndRecreation(const fs::path& path) {
    Database test(path);
    const auto alice = test.Session(), bob = test.Session("bob");
    SessionResult result;
    Ok(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "alpha", &result));
    Require(!result.replayed && !result.outcome_uncertain, "new namespace was replayed or uncertain");
    const auto original_id = test.Id("alpha");
    Ok(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "alpha", &result));
    Require(result.replayed && test.Id("alpha") == original_id, "creation retry changed identity");
    Require(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "different", &result).IsInvalidArgument(),
            "same request number accepted another namespace");
    Require(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "alpha", &result, 0, 1).IsInvalidArgument(),
            "same request number accepted different TTL");
    Ok(NamespaceCall(test, alice, 2, NamespaceOperation::Drop, "alpha", &result, original_id));
    Require(!test.Exists("alpha"), "drop left namespace live");
    Ok(NamespaceCall(test, bob, 1, NamespaceOperation::Create, "alpha", &result, 0, 0, "bob"));
    const auto replacement_id = test.Id("alpha");
    Require(replacement_id > original_id, "namespace identity was recycled");
    Ok(NamespaceCall(test, alice, 2, NamespaceOperation::Drop, "alpha", &result, original_id));
    Require(result.replayed && test.Id("alpha") == replacement_id, "drop retry removed replacement");
    Require(NamespaceCall(test, alice, 3, NamespaceOperation::Drop, "alpha", &result, original_id).code() == Status::Code::kAborted,
            "new drop ignored stale namespace id");
    Require(NamespaceCall(test, alice, 3, NamespaceOperation::Create, "alpha", &result).IsInvalidArgument(),
            "new create adopted existing namespace");
    SessionInfo info; Ok(test.store->Validate("alice", alice.id, &info));
    Require(info.last_request_number == 2, "rejected command consumed a request number");
    test.Reopen();
    Ok(NamespaceCall(test, alice, 2, NamespaceOperation::Drop, "alpha", &result, original_id));
    Require(result.replayed && test.Id("alpha") == replacement_id, "restart lost drop receipt");
    Ok(NamespaceCall(test, alice, 3, NamespaceOperation::Drop, "alpha", &result, replacement_id));
    Ok(NamespaceCall(test, bob, 1, NamespaceOperation::Create, "alpha", &result, 0, 0, "bob"));
    Require(result.replayed && !test.Exists("alpha"), "old create resurrected a subsequently dropped namespace");
    for (const auto name : {"", "default", "__axiom_server_sessions_v1", "__axiom_server_future"}) {
        Require(NamespaceCall(test, alice, 4, NamespaceOperation::Create, name, &result).IsInvalidArgument(),
                "reserved namespace creation accepted");
        Require(NamespaceCall(test, alice, 4, NamespaceOperation::Drop, name, &result, replacement_id).IsInvalidArgument(),
                "reserved namespace drop accepted");
    }
    Require(NamespaceCall(test, alice, 4, NamespaceOperation::Create, "owned", &result, 0, 0, "bob").IsNotFound(),
            "another principal used namespace session");
    Require(!test.store->RequiresRecovery(), "known rejections latched recovery");
    Ok(NamespaceCall(test, alice, 4, NamespaceOperation::Create, "after-rejections", &result));
    test.Close();
}

void Child(const std::function<void()>& run) {
    std::cout.flush();
    const auto pid = fork(); Require(pid >= 0, "fork namespace fixture");
    if (!pid) {
        try { run(); ::_exit(0); }
        catch (const std::exception& error) { std::cerr << "namespace child: " << error.what() << std::endl; ::_exit(2); }
    }
    int status = 0;
    Require(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "namespace crash child failed");
}

void IndependentData(const fs::path& path) {
    struct Hold {
        std::promise<void> entered, release;
        std::shared_future<void> released = release.get_future().share();
        std::atomic<bool> first{true};
    };
    auto hold = std::make_shared<Hold>();
    Database test(path, [hold](std::string_view point) {
        if (point == "namespace_intent_durable" && hold->first.exchange(false)) {
            hold->entered.set_value(); hold->released.wait();
        }
    });
    const auto alice = test.Session(), bob = test.Session("bob");
    auto active = std::async(std::launch::async, [&] {
        SessionResult result;
        return NamespaceCall(test, alice, 1, NamespaceOperation::Create, "held", &result);
    });
    std::future<Status> independent;
    struct Release {
        std::shared_ptr<Hold> hold;
        bool done = false;
        ~Release() { if (!done) hold->release.set_value(); }
    } release{hold};
    Require(hold->entered.get_future().wait_for(5s) == std::future_status::ready, "namespace command never reached durable intent");
    SessionResult result;
    Require(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "held", &result).IsBusy(), "same session bypassed command owner");
    Require(NamespaceCall(test, bob, 1, NamespaceOperation::Create, "second", &result, 0, 0, "bob").IsBusy(),
            "concurrent command replaced the one pending intent");
    independent = std::async(std::launch::async, [&] {
        SessionResult data; WriteOptions sync; sync.sync = true;
        return test.store->Execute("bob", bob.id, 1, "independent", sync,
            [](WriteBatch* batch) { return batch->Put("independent", "value"); }, &data);
    });
    Require(independent.wait_for(5s) == std::future_status::ready, "namespace command blocked unrelated data work");
    Ok(independent.get());
    Require(test.store->Close("alice", alice.id).IsBusy(), "close bypassed active namespace owner");
    hold->release.set_value(); release.done = true; Ok(active.get());
    Ok(NamespaceCall(test, bob, 2, NamespaceOperation::Create, "second", &result, 0, 0, "bob"));
    Require(test.Exists("held") && test.Exists("second") && !test.store->RequiresRecovery(), "command drain lost catalog state");
    test.Close();
}

void PendingFailure(const fs::path& path) {
    Database test(path, [](std::string_view point) {
        if (point == "namespace_intent_durable") throw std::runtime_error("held administrative failure");
    });
    const auto alice = test.Session(), bob = test.Session("bob");
    SessionResult result;
    Require(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "pending", &result).code() == Status::Code::kIncomplete &&
            result.outcome_uncertain && test.store->RequiresRecovery(), "durable intent failure lost uncertainty");
    Require(!test.Exists("pending"), "failure fixture passed catalog boundary");
    Require(test.store->Close("alice", alice.id).code() == Status::Code::kIncomplete,
            "close discarded a pending namespace command");
    Require(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "pending", &result).code() == Status::Code::kIncomplete,
            "pending command was blindly retried");
    WriteOptions sync; sync.sync = true;
    Ok(test.store->Execute("bob", bob.id, 1, "independent-data", sync,
        [](WriteBatch* batch) { return batch->Put("independent", "preserved"); }, &result));
    Require(NamespaceCall(test, bob, 2, NamespaceOperation::Create, "second", &result, 0, 0, "bob").code() == Status::Code::kIncomplete,
            "another command overwrote pending intent");
    test.Reopen();
    Require(test.Exists("pending") && !test.Exists("second") && !test.store->RequiresRecovery(), "reopen failed to resolve intent");
    Ok(NamespaceCall(test, alice, 1, NamespaceOperation::Create, "pending", &result));
    Require(result.replayed && !result.outcome_uncertain, "recovered command did not replay");
    Ok(NamespaceCall(test, bob, 2, NamespaceOperation::Create, "second", &result, 0, 0, "bob"));
    std::vector<uint8_t> bytes; Ok(test.db->Get({}, "independent", &bytes));
    Require(std::string(bytes.begin(), bytes.end()) == "preserved", "recovery lost independent session data");
    Ok(test.store->Close("alice", alice.id));
    test.Close();
}

void LiveExpiry(const fs::path& path) {
    Database test(path, [](std::string_view point) {
        if (point == "namespace_intent_durable") throw std::runtime_error("expiry fixture pending command");
    });
    const auto session = test.Session();
    SessionResult result;
    Require(NamespaceCall(test, session, 1, NamespaceOperation::Create, "live-expiry", &result).code() == Status::Code::kIncomplete,
            "expiry fixture did not retain pending command");
    test.now = kNow + 10000;
    SessionInfo replacement;
    Require(test.store->Create("bob", 10000, &replacement).code() == Status::Code::kIncomplete && test.store->Size() == 1,
            "live expiry pruned a pending namespace owner");
    test.Reopen();
    Require(test.Exists("live-expiry") && test.store->Size() == 0, "reopen did not finish intent before expiry cleanup");
    test.Close();
}

void CorruptIntent(const fs::path& path) {
    Database test(path, [](std::string_view point) {
        if (point == "namespace_intent_durable") throw std::runtime_error("corruption fixture pending command");
    });
    const auto session = test.Session(); SessionResult result;
    Require(NamespaceCall(test, session, 1, NamespaceOperation::Create, "must-stay-absent", &result).code() == Status::Code::kIncomplete,
            "corruption fixture did not retain intent");
    std::unique_ptr<ColumnFamilyHandle> metadata; Ok(test.db->GetColumnFamily(SessionStore::kSessionCF, &metadata));
    std::vector<uint8_t> bytes; Ok(test.db->Get({}, *metadata, "namespace/pending", &bytes));
    Require(!bytes.empty(), "empty pending intent"); bytes.back() ^= 1;
    WriteOptions sync; sync.sync = true;
    Ok(test.db->Put(sync, *metadata, "namespace/pending", Slice(bytes.data(), bytes.size())));
    test.Close();
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), path.string(), &db));
    std::unique_ptr<SessionStore> store;
    Require(SessionStore::Open(*db, path.string(), Limits(), &store, [] { return kNow; }).IsCorruption() && !store,
            "corrupt intent was adopted");
    std::unique_ptr<ColumnFamilyHandle> absent;
    Require(db->GetColumnFamily("must-stay-absent", &absent).IsNotFound(), "corrupt intent changed the catalog");
    Ok(db->GetColumnFamily(SessionStore::kSessionCF, &metadata));
    std::vector<uint8_t> retained; Ok(db->Get({}, *metadata, "namespace/pending", &retained));
    Require(retained == bytes, "corrupt intent evidence was removed");
    Ok(db->Close());
}

void CatalogBarrierFailure(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db", evidence = root / "session.txt";
    Child([&] {
        Database test(path, [](std::string_view point) {
            if (point == "namespace_intent_durable") refuse_directory_sync = true;
        });
        const auto session = test.Session();
        std::ofstream file(evidence); file << session.id; file.close(); Require(file.good(), "write barrier fixture evidence");
        SessionResult result;
        const auto status = NamespaceCall(test, session, 1, NamespaceOperation::Create, "barrier", &result);
        Require(status.code() == Status::Code::kIncomplete && result.outcome_uncertain && test.store->RequiresRecovery(),
                "failed catalog directory barrier acknowledged namespace creation");
        ::_exit(0);
    });
    Child([&] {
        std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), path.string(), &db));
        std::unique_ptr<ColumnFamilyHandle> visible; Ok(db->GetColumnFamily("barrier", &visible));
        std::unique_ptr<SessionStore> store;
        bool reached = false;
        const auto status = SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store, [] { return kNow; },
            [&](std::string_view point) {
                if (point == "namespace_intent_durable") { reached = true; refuse_directory_sync = true; }
            });
        Require(reached && status.IsIOError() && !store,
                "visible catalog entry bypassed the recovery durability barrier");
        ::_exit(0);
    });
    std::string id; std::ifstream file(evidence); file >> id; Require(bool(file), "read barrier fixture evidence");
    Database test(path);
    SessionInfo session; session.id = id;
    SessionResult result;
    Ok(NamespaceCall(test, session, 1, NamespaceOperation::Create, "barrier", &result));
    Require(result.replayed && !result.outcome_uncertain && test.Exists("barrier"), "recovery did not settle catalog barrier");
    test.Close();
}

void ExpiredIntent(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db", evidence = root / "session.txt";
    Child([&] {
        Database test(path, [](std::string_view point) { if (point == "namespace_intent_durable") ::_exit(0); });
        const auto session = test.Session();
        std::ofstream file(evidence); file << session.id; file.close(); Require(file.good(), "write expired intent evidence");
        SessionResult result;
        Ok(NamespaceCall(test, session, 1, NamespaceOperation::Create, "accepted-before-expiry", &result));
        throw std::runtime_error("expired intent crash hook not reached");
    });
    std::string id; std::ifstream file(evidence); file >> id; Require(bool(file), "read expired intent evidence");
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), path.string(), &db));
    std::unique_ptr<SessionStore> store;
    Ok(SessionStore::Open(*db, path.string(), Limits(), &store, [] { return kNow + 10000; }));
    std::unique_ptr<ColumnFamilyHandle> family; Ok(db->GetColumnFamily("accepted-before-expiry", &family));
    SessionInfo session;
    Require(store->Size() == 0 && store->Validate("alice", id, &session).IsNotFound(),
            "intent recovery resurrected expired session");
    Ok(db->GetColumnFamily(SessionStore::kSessionCF, &family));
    std::vector<uint8_t> bytes;
    Require(db->Get({}, *family, "namespace/pending", &bytes).IsNotFound(), "expired command left pending metadata");
    Require(!store->RequiresRecovery(), "completed expiry recovery stayed latched");
    store.reset(); Ok(db->Close());
}

void PendingCheckpoint(const fs::path& root) {
    for (const auto stage : {"namespace_intent_durable", "namespace_catalog_durable"}) {
        const auto directory = root / stage, copy = directory / "checkpoint";
        Database* active = nullptr;
        bool captured = false;
        Database test(directory / "db", [&](std::string_view point) {
            if (active && !captured && point == stage) {
                captured = true;
                Ok(active->db->CreateCheckpoint(copy.string()));
            }
        });
        active = &test;
        const auto session = test.Session();
        SessionResult result;
        Ok(NamespaceCall(test, session, 1, NamespaceOperation::Create, "checkpoint-command", &result));
        Require(captured, "pending checkpoint boundary was not captured");
        const auto expected = test.Id("checkpoint-command");
        Database restored(copy);
        Require(restored.Id("checkpoint-command") == expected, "checkpoint recovery changed namespace identity");
        Ok(NamespaceCall(restored, session, 1, NamespaceOperation::Create, "checkpoint-command", &result));
        Require(result.replayed && !result.outcome_uncertain, "checkpoint did not recover namespace receipt");
        restored.Close(); test.Close();
    }
}

void CrashBoundaries(const fs::path& root) {
    for (auto operation : {NamespaceOperation::Create, NamespaceOperation::Drop}) {
        for (const auto stage : {"before_namespace_intent", "namespace_intent_durable",
                                "namespace_catalog_durable", "namespace_receipt_durable"}) {
            const auto directory = root / (std::to_string(static_cast<int>(operation)) + "-" + stage);
            fs::create_directories(directory);
            const auto evidence = directory / "attempt.txt", path = directory / "db";
            Child([&] {
                Database test(path, [&](std::string_view point) { if (point == stage) ::_exit(0); });
                const auto session = test.Session();
                uint64_t target = 0;
                if (operation == NamespaceOperation::Drop) {
                    std::unique_ptr<ColumnFamilyHandle> family;
                    Ok(test.db->CreateColumnFamily("victim", {}, &family)); target = family->id();
                    WriteOptions sync; sync.sync = true;
                    Ok(test.db->Put(sync, *family, "old", "value"));
                } else Require(test.db->GetIntProperty("axiom.next-column-family-id", &target), "read expected create id");
                std::ofstream file(evidence); file << session.id << '\n' << target << '\n'; file.close();
                Require(file.good(), "persist namespace crash evidence");
                SessionResult result;
                Ok(NamespaceCall(test, session, 1, operation, "victim", &result,
                    operation == NamespaceOperation::Drop ? static_cast<uint32_t>(target) : 0));
                throw std::runtime_error("namespace crash hook not reached");
            });
            SessionInfo session; uint32_t target = 0;
            std::ifstream file(evidence); file >> session.id >> target;
            Require(bool(file) && session.id.size() == 64 && target, "read namespace crash evidence");
            Database test(path);
            const bool committed = std::string_view(stage) != "before_namespace_intent";
            Require(test.Exists("victim") == (operation == NamespaceOperation::Create ? committed : !committed),
                    "recovery did not finish the accepted catalog command");
            SessionInfo current; Ok(test.store->Validate("alice", session.id, &current));
            Require(current.last_request_number == (committed ? 1u : 0u), "catalog recovery split its receipt");
            SessionResult result;
            Ok(NamespaceCall(test, session, 1, operation, "victim", &result,
                operation == NamespaceOperation::Drop ? target : 0));
            Require(result.replayed == committed, "crash retry executed the wrong number of catalog commands");
            if (operation == NamespaceOperation::Create) Require(test.Id("victim") == target, "creation recovery changed id");
            test.Reopen();
            Ok(NamespaceCall(test, session, 1, operation, "victim", &result,
                operation == NamespaceOperation::Drop ? target : 0));
            Require(result.replayed && !result.outcome_uncertain, "second reopen lost settled namespace receipt");
            test.Close();
        }
    }
}
}

int main() {
    char pattern[] = "/tmp/axiom-server-namespaces-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        OrderingAndRecreation(root / "ordering");
        IndependentData(root / "independent");
        PendingFailure(root / "failure");
        LiveExpiry(root / "live-expiry");
        CorruptIntent(root / "corrupt");
        CatalogBarrierFailure(root / "barrier");
        ExpiredIntent(root / "expired");
        PendingCheckpoint(root / "checkpoint");
        CrashBoundaries(root / "crashes");
        fs::remove_all(root);
        std::cout << "PASS namespace receipts, exact identities, crash/checkpoint recovery, expiry, failure containment and independent data work\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
