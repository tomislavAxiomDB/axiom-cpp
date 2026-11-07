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
#include <thread>
#include <unistd.h>

namespace { thread_local bool fail_sync = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" int __wrap_fsync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}

namespace axiom {
struct WalDurabilityTestPeer {
    static void BeforeSync(DB& db, std::function<void()> hook) {
        db.SetWalDurabilityTestHooks(std::move(hook), {});
    }
};
namespace server {
struct SessionStoreTestPeer {
    static Status Open(DB& db, const std::string& path, SessionConfig config,
                       std::unique_ptr<SessionStore>* output, SessionStore::Clock clock,
                       std::function<void(std::string_view)> hook) {
        return SessionStore::OpenImpl(db, path, config, output, std::move(clock), std::move(hook));
    }
};
}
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
    // Isolated correctness geometry, never an engine or benchmark profile.
    Options result;
    result.memory_budget_bytes = 8u << 20;
    result.memtable_bytes = 256u << 10;
    result.memtable_shards = 2;
    result.adaptive_memtable_shards = false;
    result.flush_threads = result.compaction_threads = 2;
    result.k_l0 = result.k_general = 2;
    result.routing_bits = 12;
    return result;
}
SessionConfig Limits() { return {4, 2, 16u << 10, 10000}; }
uint64_t Clock() { return 100000; }
std::string Value(DB& db, const ColumnFamilyHandle& family, const std::string& key,
                  uint64_t* sequence = nullptr) {
    std::vector<uint8_t> bytes;
    if (sequence) Ok(db.GetWithSeq({}, family, key, &bytes, sequence));
    else Ok(db.Get({}, family, key, &bytes));
    return {bytes.begin(), bytes.end()};
}
std::string ReadFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.good(), "read fixture evidence");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void WriteFile(const fs::path& path, const std::string& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(value.data(), value.size()); output.close();
    Require(output.good(), "write fixture evidence");
}
void Child(const std::function<void()>& run) {
    std::cout.flush();
    const auto pid = fork();
    Require(pid >= 0, "fork session fixture");
    if (!pid) {
        try { run(); ::_exit(0); }
        catch (const std::exception& error) {
            std::cerr << "session child: " << error.what() << std::endl; ::_exit(2);
        }
    }
    int status = 0;
    Require(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "session crash/failure child failed");
}
struct Database {
    fs::path path;
    std::atomic<uint64_t> now{Clock()};
    SessionConfig config = Limits();
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    explicit Database(fs::path directory) : path(std::move(directory)) { Open(); }
    void Open() {
        Ok(DB::Open(Fixture(), path.string(), &db));
        Ok(SessionStore::Open(*db, path.string(), config, &store, [this] { return now.load(); }));
    }
    void Close() { store.reset(); Ok(db->Close()); db.reset(); }
    void Reopen() { Close(); Open(); }
    SessionInfo Create(const std::string& principal = "alice", uint64_t lifetime = 10000) {
        SessionInfo info; Ok(store->Create(principal, lifetime, &info)); return info;
    }
    Status Put(const SessionInfo& session, uint64_t number, const std::string& canonical,
               SessionResult* result, const std::string& value = "value", bool sync = true) {
        WriteOptions writes; writes.sync = sync;
        return store->Execute("alice", session.id, number, canonical, writes,
            [&](WriteBatch* batch) { return batch->Put("key", value); }, result);
    }
};

void OrderingAndRestart(const fs::path& path) {
    Database test(path);
    const auto session = test.Create();
    Require(session.id.size() == 64 && session.created_unix_ms == Clock() &&
            session.expires_unix_ms == Clock() + 10000 && session.last_request_number == 0,
            "created session descriptor mismatch");
    const auto sidecar = ReadFile(path / SessionStore::kIdentityFile);
    SessionResult result;
    Require(test.Put(session, 0, "put/default/key/value", &result).IsInvalidArgument(), "request zero accepted");
    Require(test.Put(session, 2, "put/default/key/value", &result).IsInvalidArgument(), "request gap accepted");
    const std::string binary("a\0b\xff", 4);
    int builds = 0;
    WriteOptions writes; writes.sync = true;
    const std::string canonical("put/default/key/\0binary", 23);
    auto build = [&](WriteBatch* batch) { ++builds; return batch->Put("key", binary); };
    Ok(test.store->Execute("alice", session.id, 1, canonical, writes, build, &result));
    Require(!result.replayed && !result.outcome_uncertain && builds == 1, "first write result mismatch");
    uint64_t sequence = 0, replay_sequence = 0;
    Require(Value(*test.db, test.db->DefaultColumnFamily(), "key", &sequence) == binary, "binary write changed");
    Ok(test.store->Execute("alice", session.id, 1, canonical, writes, build, &result));
    Require(result.replayed && !result.outcome_uncertain && builds == 1, "duplicate rebuilt its mutation");
    Value(*test.db, test.db->DefaultColumnFamily(), "key", &replay_sequence);
    Require(sequence == replay_sequence, "duplicate rewrote the value with another native sequence");
    Require(test.Put(session, 1, "different-content", &result).IsInvalidArgument(), "same number accepted different content");
    writes.sync = false;
    Require(test.store->Execute("alice", session.id, 1, canonical, writes, build, &result).IsInvalidArgument(),
            "same number accepted different durability");
    test.Reopen();
    Require(ReadFile(path / SessionStore::kIdentityFile) == sidecar, "reopen changed immutable server identity");
    writes.sync = true;
    Ok(test.store->Execute("alice", session.id, 1, canonical, writes, build, &result));
    Require(result.replayed && builds == 1, "restart forgot durable receipt");
    Value(*test.db, test.db->DefaultColumnFamily(), "key", &replay_sequence);
    Require(sequence == replay_sequence, "restart replay rewrote user data");
    Ok(test.Put(session, 2, "put/default/key/second", &result, "second"));
    Require(!result.replayed, "next request mistaken for replay");
    Require(test.store->Execute("alice", session.id, 1, canonical, writes, build, &result).IsInvalidArgument(),
            "superseded receipt was replayed");
    SessionInfo info;
    Ok(test.store->Validate("alice", session.id, &info));
    Require(info.last_request_number == 2, "validation lost latest request number");
    Require(test.store->Validate("mallory", session.id, &info).IsNotFound(), "principal ownership leaked");
    Require(test.store->Execute("mallory", session.id, 3, "other", writes, build, &result).IsNotFound(),
            "another principal used session");
    Require(test.store->Close("mallory", session.id).IsNotFound(), "another principal closed session");
    Ok(test.store->Close("alice", session.id));
    Require(test.store->Validate("alice", session.id, &info).IsNotFound(), "closed session remained registered");
    Require(test.Put(session, 3, "closed", &result).IsNotFound(), "closed session implicitly recreated");
    test.Reopen();
    Require(test.Put(session, 3, "closed", &result).IsNotFound(), "restart recreated closed session");
    test.Close();
}

void CapacityExpiryAndBounds(const fs::path& path) {
    Database test(path);
    auto first = test.Create("alice", 10);
    test.Create("alice", 10);
    SessionInfo info;
    Require(test.store->Create("alice", 10, &info).IsBusy(), "principal capacity not enforced");
    test.Create("bob", 10); test.Create("carol", 10);
    Require(test.store->Create("dave", 10, &info).IsBusy(), "global capacity not enforced");
    Require(test.store->Create("dave", 0, &info).IsInvalidArgument(), "zero lifetime accepted");
    Require(test.store->Create("dave", 10001, &info).IsInvalidArgument(), "lifetime cap ignored");
    Require(test.store->Create("", 10, &info).IsInvalidArgument(), "empty principal accepted");
    Require(test.store->Create(std::string("a\0b", 3), 10, &info).IsInvalidArgument(), "NUL principal accepted");
    test.now = first.expires_unix_ms;
    SessionResult result;
    Require(test.Put(first, 1, "expired", &result).IsNotFound(), "expiration boundary admitted write");
    Require(test.store->Validate("alice", first.id, &info).IsNotFound(), "expiration boundary admitted validation");
    auto replacement = test.Create();
    Require(test.store->Size() == 1 && replacement.id != first.id, "expired quota or identity was reused");
    Require(test.Put(first, 1, "expired", &result).IsNotFound(), "expired session recreated");
    const std::string too_large(test.config.max_request_bytes + 1, 'x');
    Require(test.Put(replacement, 1, too_large, &result).IsInvalidArgument(), "request cap ignored");
    Ok(test.Put(replacement, 1, "allowed-after-rejection", &result));
    test.Reopen();
    Require(test.store->Size() == 1, "restart loaded expired session slots");
    test.now = replacement.expires_unix_ms;
    test.Reopen();
    Require(test.store->Size() == 0, "restart did not garbage collect expired metadata");
    test.store->Stop();
    Require(test.store->Create("alice", 10, &info).code() == Status::Code::kShutdownInProgress,
            "stopping store admitted a new session");
    test.Close();
}

void LazyReplayAndAtomicValidation(const fs::path& path) {
    Database test(path);
    const auto session = test.Create();
    std::unique_ptr<ColumnFamilyHandle> family;
    Ok(test.db->CreateColumnFamily("temporary", {}, &family));
    SessionResult result;
    int builds = 0;
    auto build = [&](WriteBatch* batch) {
        ++builds;
        std::unique_ptr<ColumnFamilyHandle> current;
        auto status = test.db->GetColumnFamily("temporary", &current);
        return status.ok() ? batch->Put(*current, "key", "original") : status;
    };
    WriteOptions writes; writes.sync = true;
    Ok(test.store->Execute("alice", session.id, 1, "put/temporary/key/original", writes, build, &result));
    Ok(test.db->DropColumnFamily(*family)); family.reset();
    Ok(test.store->Execute("alice", session.id, 1, "put/temporary/key/original", writes, build, &result));
    Require(result.replayed && builds == 1, "replay depended on a dropped family lookup");
    Ok(test.db->CreateColumnFamily("temporary", {}, &family));
    Ok(test.store->Execute("alice", session.id, 1, "put/temporary/key/original", writes, build, &result));
    std::vector<uint8_t> bytes;
    Require(result.replayed && builds == 1 && test.db->Get({}, *family, "key", &bytes).IsNotFound(),
            "replay touched replacement family");

    std::unique_ptr<ColumnFamilyHandle> metadata;
    Ok(test.db->GetColumnFamily(SessionStore::kSessionCF, &metadata));
    Require(SessionStore::IsInternalNamespace(SessionStore::kSessionCF) &&
            SessionStore::IsInternalNamespace("__axiom_server_future") &&
            !SessionStore::IsInternalNamespace("default"), "reserved namespace boundary mismatch");
    auto invalid = [&](WriteBatch* batch) {
        auto status = batch->Put("must-stay-absent", "bad");
        return status.ok() ? batch->Put(*metadata, "schema", "hijacked") : status;
    };
    Require(test.store->Execute("alice", session.id, 2, "invalid-private-write", writes, invalid, &result).IsInvalidArgument(),
            "user batch changed receipt metadata");
    Require(test.db->Get({}, "must-stay-absent", &bytes).IsNotFound(), "rejected batch partially published");
    Require(test.store->Execute("alice", session.id, 2, "empty", writes,
        [](WriteBatch*) { return Status{}; }, &result).IsInvalidArgument(), "empty mutation consumed a receipt");
    Require(test.store->Execute("alice", session.id, 2, "busy", writes,
        [](WriteBatch*) { return Status::Busy("known precommit rejection"); }, &result).IsBusy() && !result.outcome_uncertain,
        "precommit rejection became indeterminate");
    Ok(test.Put(session, 2, "valid-after-invalid", &result));
    Require(!result.replayed, "invalid batch consumed request number");
    test.Close();
}

void IndependentSessions(const fs::path& path) {
    Database test(path);
    const auto first = test.Create(), second = test.Create();
    struct Hold {
        std::promise<void> entered, release;
        std::shared_future<void> released = release.get_future().share();
    };
    auto hold = std::make_shared<Hold>();
    auto active = std::async(std::launch::async, [&] {
        SessionResult result;
        return test.store->Execute("alice", first.id, 1, "held-first", {}, [&](WriteBatch* batch) {
            hold->entered.set_value(); hold->released.wait(); return batch->Put("first", "one");
        }, &result);
    });
    std::future<Status> independent;
    struct Release {
        std::shared_ptr<Hold> state;
        bool done = false;
        ~Release() { if (!done) state->release.set_value(); }
    } cleanup{hold};
    Require(hold->entered.get_future().wait_for(5s) == std::future_status::ready, "held session never entered builder");
    SessionResult result;
    Require(test.Put(first, 1, "held-first", &result).IsBusy(), "same session waited instead of rejecting Busy");
    SessionInfo info;
    Require(test.store->Validate("alice", first.id, &info).IsBusy(), "validation bypassed session operation ownership");
    Require(test.store->Close("alice", first.id).IsBusy(), "close bypassed active session operation");
    independent = std::async(std::launch::async, [&] {
        SessionResult independent_result;
        return test.Put(second, 1, "independent", &independent_result);
    });
    Require(independent.wait_for(5s) == std::future_status::ready, "one session held global mutation ownership");
    Ok(independent.get());
    hold->release.set_value(); cleanup.done = true;
    Ok(active.get());
    Require(Value(*test.db, test.db->DefaultColumnFamily(), "first") == "one", "held session lost mutation");
    test.Close();
}

void CreationExpiryRace(const fs::path& path) {
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    Ok(DB::Open(Fixture(), path.string(), &db));
    std::atomic<uint64_t> now{Clock()};
    struct Hold {
        std::promise<void> entered, release;
        std::shared_future<void> released = release.get_future().share();
        std::atomic<bool> first{true};
    };
    auto hold = std::make_shared<Hold>();
    Ok(SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store, [&] { return now.load(); },
        [hold](std::string_view point) {
            if (point == "session_create_indexed" && hold->first.exchange(false)) {
                hold->entered.set_value(); hold->released.wait();
            }
        }));
    SessionInfo expired;
    auto creating = std::async(std::launch::async, [&] { return store->Create("alice", 10, &expired); });
    struct Release {
        std::shared_ptr<Hold> state;
        bool done = false;
        ~Release() { if (!done) state->release.set_value(); }
    } cleanup{hold};
    Require(hold->entered.get_future().wait_for(5s) == std::future_status::ready, "create never indexed descriptor");
    now = Clock() + 10;
    SessionInfo replacement;
    Ok(store->Create("bob", 10000, &replacement));
    Require(store->Size() == 1, "expiry cleanup did not release pending creation slot");
    hold->release.set_value(); cleanup.done = true;
    Require(creating.get().code() == Status::Code::kTimedOut && expired.id.empty(),
            "retired creation acknowledged an unregistered identifier");
    std::unique_ptr<ColumnFamilyHandle> family;
    Ok(db->GetColumnFamily(SessionStore::kSessionCF, &family));
    auto iterator = db->NewIterator({}, *family);
    size_t rows = 0;
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) ++rows;
    Ok(iterator->status());
    Require(rows == 2, "retired creation resurrected private metadata"); // schema + replacement
    iterator.reset(); store.reset(); Ok(db->Close());
}

void NativeTransactionReceipt(const fs::path& path) {
    Database test(path);
    const auto session = test.Create();
    WriteOptions writes; writes.sync = true;
    std::unique_ptr<Transaction> transaction;
    Ok(test.db->BeginTransaction(writes, {}, &transaction));
    Ok(transaction->Put("transaction-key", "transaction-value"));
    SessionResult result;
    int commits = 0;
    auto commit = [&](const ColumnFamilyHandle& family, Slice key, Slice value) {
        ++commits;
        auto status = transaction->Put(family, key, value);
        return status.ok() ? transaction->Commit() : status;
    };
    Ok(test.store->ExecuteTransaction("alice", session.id, 1, "commit/transaction-identity", writes, commit, &result));
    transaction.reset();
    Require(commits == 1 && Value(*test.db, test.db->DefaultColumnFamily(), "transaction-key") == "transaction-value",
            "native transaction receipt lost user mutation");
    test.Reopen();
    Ok(test.store->ExecuteTransaction("alice", session.id, 1, "commit/transaction-identity", writes, commit, &result));
    Require(result.replayed && commits == 1, "restart replay accessed a retired native transaction");
    test.Close();
}

void IndeterminateCallbacks(const fs::path& path) {
    Database test(path);
    const auto session = test.Create();
    SessionResult result;
    auto throws = [](WriteBatch*) -> Status { throw std::runtime_error("indeterminate integration exception"); };
    Require(test.store->Execute("alice", session.id, 1, "indeterminate", {}, throws, &result).code() == Status::Code::kIncomplete &&
            result.outcome_uncertain, "callback exception lost uncertainty");
    int builds = 0;
    auto build = [&](WriteBatch* batch) { ++builds; return batch->Put("key", "once"); };
    Require(test.store->Execute("alice", session.id, 1, "indeterminate", {}, build, &result).code() == Status::Code::kIncomplete &&
            result.outcome_uncertain && builds == 0, "unresolved exception reapplied without recovery");
    test.Reopen();
    Ok(test.store->Execute("alice", session.id, 1, "indeterminate", {}, build, &result));
    Require(!result.replayed && builds == 1, "restart could not resolve absent receipt");
    std::unique_ptr<ColumnFamilyHandle> metadata;
    Ok(test.db->GetColumnFamily(SessionStore::kSessionCF, &metadata));
    Ok(test.db->Put({}, *metadata, "session/" + session.id, "corrupt"));
    Require(test.store->Execute("alice", session.id, 1, "indeterminate", {}, build, &result).IsCorruption() &&
            result.outcome_uncertain && builds == 1, "corrupt receipt lookup reapplied a possible prior commit");
    test.Close();
}

void ReceiptReadExceptions(const fs::path& path) {
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    Ok(DB::Open(Fixture(), path.string(), &db));
    bool throw_read = false;
    Ok(SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store, Clock,
        [&](std::string_view point) {
            if (throw_read && point == "before_session_receipt_read")
                throw std::runtime_error("receipt read allocation/I/O exception");
        }));
    SessionInfo session; Ok(store->Create("alice", 10000, &session));
    SessionResult result; WriteOptions writes; writes.sync = true;
    int builds = 0;
    auto build = [&](WriteBatch* batch) { ++builds; return batch->Put("key", "once"); };
    Ok(store->Execute("alice", session.id, 1, "read-exception", writes, build, &result));
    throw_read = true;
    Require(store->Execute("alice", session.id, 1, "read-exception", writes, build, &result).code() == Status::Code::kIncomplete &&
            result.outcome_uncertain && builds == 1, "thrown receipt read falsely reported no possible prior commit");
    throw_read = false;
    Ok(store->Execute("alice", session.id, 1, "read-exception", writes, build, &result));
    Require(result.replayed && !result.outcome_uncertain && builds == 1, "read exception destroyed existing receipt");
    store.reset(); Ok(db->Close());
}

void BootstrapRejection(const fs::path& root) {
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    std::unique_ptr<ColumnFamilyHandle> family;
    auto options = Fixture(); options.disable_wal = true;
    const auto nowal = root / "nowal";
    Ok(DB::Open(options, nowal.string(), &db));
    Require(SessionStore::Open(*db, nowal.string(), Limits(), &store, Clock).IsInvalidArgument(), "WAL-off session store accepted");
    Require(!fs::exists(nowal / SessionStore::kIdentityFile) &&
            db->GetColumnFamily(SessionStore::kSessionCF, &family).IsNotFound(), "WAL-off rejection mutated metadata");
    Ok(db->Close()); db.reset();
    const auto reserved = root / "reserved";
    Ok(DB::Open(Fixture(), reserved.string(), &db));
    Ok(db->CreateColumnFamily(SessionStore::kSessionCF, {}, &family));
    Ok(db->Put({}, *family, "user-data", "must-not-adopt"));
    Require(SessionStore::Open(*db, reserved.string(), Limits(), &store, Clock).IsInvalidArgument(), "unowned reserved family adopted");
    Require(!fs::exists(reserved / SessionStore::kIdentityFile), "rejected family acquired ownership sidecar");
    Require(Value(*db, *family, "user-data") == "must-not-adopt", "rejected family changed user data");
    family.reset(); Ok(db->Close()); db.reset();
    Database first(root / "first");
    const auto identity = ReadFile(first.path / SessionStore::kIdentityFile);
    first.Close();
    const auto second = root / "second";
    Ok(DB::Open(Fixture(), second.string(), &db));
    WriteFile(second / SessionStore::kIdentityFile, identity);
    Require(SessionStore::Open(*db, second.string(), Limits(), &store, Clock).IsCorruption(), "foreign database sidecar adopted");
    Require(ReadFile(second / SessionStore::kIdentityFile) == identity, "foreign sidecar overwritten");
    Ok(db->Close()); db.reset();
    Ok(DB::Open(Fixture(), first.path.string(), &db));
    auto damaged = identity; damaged.back() = 'x';
    WriteFile(first.path / SessionStore::kIdentityFile, damaged);
    Require(SessionStore::Open(*db, first.path.string(), Limits(), &store, Clock).IsCorruption(), "corrupt sidecar accepted");
    Require(ReadFile(first.path / SessionStore::kIdentityFile) == damaged, "corrupt sidecar overwritten");
    Ok(db->Close());
}

void MetadataValidation(const fs::path& path) {
    Database test(path);
    test.Create(); test.Create();
    test.store.reset();
    auto limits = Limits(); limits.max_sessions_per_principal = 1;
    Require(SessionStore::Open(*test.db, path.string(), limits, &test.store, Clock).IsBusy(), "reduced principal quota silently discarded sessions");
    limits = Limits(); limits.max_lifetime_ms = 9999;
    Require(SessionStore::Open(*test.db, path.string(), limits, &test.store, Clock).IsInvalidArgument(), "incompatible lifetime config accepted");
    limits = Limits(); limits.max_request_bytes = 1;
    Require(SessionStore::Open(*test.db, path.string(), limits, &test.store, Clock).IsCorruption(), "oversized retained descriptor accepted");
    std::unique_ptr<ColumnFamilyHandle> family;
    Ok(test.db->GetColumnFamily(SessionStore::kSessionCF, &family));
    Ok(test.db->Put({}, *family, "unknown-metadata", "value"));
    Require(SessionStore::Open(*test.db, path.string(), Limits(), &test.store, Clock).IsCorruption(), "unknown private metadata adopted");
    test.Close();
}

void BootstrapCrashes(const fs::path& root) {
    for (const auto stage : {"bootstrap_intent_durable", "bootstrap_family_created", "bootstrap_marker_durable"}) {
        const auto path = root / stage;
        Child([&] {
            std::unique_ptr<DB> db;
            std::unique_ptr<SessionStore> store;
            Ok(DB::Open(Fixture(), path.string(), &db));
            Ok(SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store, Clock,
                [&](std::string_view point) { if (point == stage) ::_exit(0); }));
            throw std::runtime_error("bootstrap crash hook was not reached");
        });
        const auto intent = ReadFile(path / SessionStore::kIdentityFile);
        Database test(path);
        Require(ReadFile(path / SessionStore::kIdentityFile) == intent, "bootstrap recovery changed ownership identity");
        const auto session = test.Create();
        SessionResult result; Ok(test.Put(session, 1, "after-bootstrap-recovery", &result));
        test.Close();
    }
    const auto unmarked = root / "nonempty-unmarked";
    Child([&] {
        std::unique_ptr<DB> db;
        std::unique_ptr<SessionStore> store;
        Ok(DB::Open(Fixture(), unmarked.string(), &db));
        Ok(SessionStoreTestPeer::Open(*db, unmarked.string(), Limits(), &store, Clock,
            [&](std::string_view point) { if (point == "bootstrap_family_created") ::_exit(0); }));
        throw std::runtime_error("unmarked-family hook was not reached");
    });
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> store;
    std::unique_ptr<ColumnFamilyHandle> family;
    Ok(DB::Open(Fixture(), unmarked.string(), &db));
    Ok(db->GetColumnFamily(SessionStore::kSessionCF, &family));
    Ok(db->Put({}, *family, "unexpected", "content"));
    Require(SessionStore::Open(*db, unmarked.string(), Limits(), &store, Clock).IsCorruption(), "nonempty unmarked family adopted");
    Require(Value(*db, *family, "unexpected") == "content", "nonempty recovery erased unknown content");
    Ok(db->Close());
}

void MutationCrashes(const fs::path& root) {
    fs::create_directories(root);
    for (const bool after : {false, true}) {
        const auto path = root / (after ? "after" : "before");
        const auto evidence = root / (after ? "after-id" : "before-id");
        Child([&] {
            std::unique_ptr<DB> db;
            std::unique_ptr<SessionStore> store;
            Ok(DB::Open(Fixture(), path.string(), &db));
            Ok(SessionStoreTestPeer::Open(*db, path.string(), Limits(), &store, Clock,
                [&](std::string_view point) {
                    if (point == (after ? "after_session_write" : "before_session_write")) ::_exit(0);
                }));
            SessionInfo session; Ok(store->Create("alice", 10000, &session));
            WriteFile(evidence, session.id);
            SessionResult result; WriteOptions writes; writes.sync = true;
            Ok(store->Execute("alice", session.id, 1, "crash/write", writes,
                [](WriteBatch* batch) { return batch->Put("key", "once"); }, &result));
            throw std::runtime_error("mutation crash hook was not reached");
        });
        Database test(path);
        const auto id = ReadFile(evidence);
        SessionInfo info; Ok(test.store->Validate("alice", id, &info));
        std::vector<uint8_t> bytes;
        const auto present = test.db->Get({}, "key", &bytes);
        Require(after ? present.ok() && info.last_request_number == 1 : present.IsNotFound() && info.last_request_number == 0,
                "recovery split mutation and receipt");
        int builds = 0; SessionResult result; WriteOptions writes; writes.sync = true;
        uint64_t sequence = 0, replay_sequence = 0;
        if (after) Value(*test.db, test.db->DefaultColumnFamily(), "key", &sequence);
        Ok(test.store->Execute("alice", id, 1, "crash/write", writes,
            [&](WriteBatch* batch) { ++builds; return batch->Put("key", "once"); }, &result));
        Require(result.replayed == after && builds == (after ? 0 : 1), "crash retry applied wrong number of mutations");
        Value(*test.db, test.db->DefaultColumnFamily(), "key", &replay_sequence);
        Require(!after || sequence == replay_sequence, "lost response caused a second native write");
        test.Close();
    }
}

void StickyDurabilityFailure(const fs::path& root) {
    fs::create_directories(root);
    const auto path = root / "db", evidence = root / "session-id";
    Child([&] {
        Database test(path);
        const auto session = test.Create();
        WriteFile(evidence, session.id);
        WalDurabilityTestPeer::BeforeSync(*test.db, [] { fail_sync = true; });
        int builds = 0; SessionResult result; WriteOptions writes; writes.sync = true;
        auto build = [&](WriteBatch* batch) { ++builds; return batch->Put("key", "uncertain"); };
        Require(test.store->Execute("alice", session.id, 1, "sticky/write", writes, build, &result).IsIOError() &&
                result.outcome_uncertain && builds == 1, "failed sync did not retain uncertain outcome");
        Require(Value(*test.db, test.db->DefaultColumnFamily(), "key") == "uncertain", "failed sync fixture never published mutation");
        SessionInfo info; Ok(test.store->Validate("alice", session.id, &info));
        Require(info.last_request_number == 1, "failed sync fixture never published atomic receipt");
        for (int retry = 0; retry < 2; ++retry) {
            Require(test.store->Execute("alice", session.id, 1, "sticky/write", writes, build, &result).IsIOError() &&
                    result.outcome_uncertain && builds == 1, "visible receipt incorrectly acknowledged failed SYNC or reapplied");
        }
        ::_exit(0); // No destructor or Close is allowed to repair the failed sync.
    });
    // fsync failed, the write did not: process exit retains the OS page cache.
    // Recovery must preserve receipt+data atomically and settle durability.
    Database test(path);
    const auto id = ReadFile(evidence);
    int builds = 0; SessionResult result; WriteOptions writes; writes.sync = true;
    Ok(test.store->Execute("alice", id, 1, "sticky/write", writes,
        [&](WriteBatch*) { ++builds; return Status::InvalidArgument("must replay"); }, &result));
    Require(result.replayed && !result.outcome_uncertain && builds == 0 &&
            Value(*test.db, test.db->DefaultColumnFamily(), "key") == "uncertain", "recovery did not settle durable receipt");
    test.Close();
}
}

int main() {
    char pattern[] = "/tmp/axiom-sessions-XXXXXX";
    const auto* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        OrderingAndRestart(root / "ordering");
        CapacityExpiryAndBounds(root / "bounds");
        LazyReplayAndAtomicValidation(root / "lazy");
        IndependentSessions(root / "concurrency");
        CreationExpiryRace(root / "creation-expiry-race");
        NativeTransactionReceipt(root / "transaction");
        IndeterminateCallbacks(root / "indeterminate");
        ReceiptReadExceptions(root / "read-exceptions");
        BootstrapRejection(root / "rejection");
        MetadataValidation(root / "metadata");
        BootstrapCrashes(root / "bootstrap-crash");
        MutationCrashes(root / "mutation-crash");
        StickyDurabilityFailure(root / "sticky");
        fs::remove_all(root);
        std::cout << "PASS durable sessions: registration, ownership, quotas, expiry, ordering, replay, concurrency, atomic transaction receipt, bootstrap/crash recovery and sticky SYNC failures\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
