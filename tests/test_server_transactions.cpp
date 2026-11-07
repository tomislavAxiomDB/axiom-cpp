#include "transactions.h"
#include "axiom/merge_operator.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace axiom::server;
using namespace std::chrono_literals;
void Require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
class Append final : public MergeOperator {
public:
    const char* Name() const override { return "server-transaction-test-append-v1"; }
    Status PartialMerge(Slice, Slice older, Slice newer, std::vector<uint8_t>* result) const override {
        result->assign(older.data(), older.data() + older.size());
        result->insert(result->end(), newer.data(), newer.data() + newer.size()); return {};
    }
    Status FullMerge(Slice key, const Slice* base, Slice operand, std::vector<uint8_t>* result) const override {
        if (base) return PartialMerge(key, *base, operand, result);
        result->assign(operand.data(), operand.data() + operand.size()); return {};
    }
};
Options Fixture() {
    // Existing small correctness geometry; no engine/benchmark configuration.
    Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    options.merge_operators["default"] = std::make_shared<Append>();
    return options;
}
SessionConfig Sessions() { return {32, 16, 16u << 10, 3600000}; }
TransactionConfig Limits() { return {8, 4, 2, 16u << 10, 128, 10000, 60000, 50}; }
WriteOptions Writes() { WriteOptions options; options.sync = true; options.lock_timeout_ms = 0; return options; }
TransactionOptions Native(bool pessimistic = false) {
    TransactionOptions options; options.lock_timeout_ms = 0;
    if (pessimistic) options.mode = TransactionOptions::Mode::kPessimistic;
    return options;
}
std::string Value(DB& db, const std::string& key) {
    std::vector<uint8_t> value; Ok(db.Get({}, key, &value)); return {value.begin(), value.end()};
}
void NoNativeState(DB& db) {
    for (const auto* property : {"axiom.num-transactions", "axiom.transaction-locks", "axiom.num-snapshots"}) {
        uint64_t value = UINT64_MAX;
        Require(db.GetIntProperty(property, &value) && value == 0, std::string("retained native state: ") + property);
    }
}
struct Env {
    std::shared_ptr<std::atomic<uint64_t>> now = std::make_shared<std::atomic<uint64_t>>(1000);
    std::unique_ptr<DB> db;
    std::unique_ptr<SessionStore> sessions;
    std::unique_ptr<TransactionManager> manager;
    explicit Env(const fs::path& path, TransactionConfig limits = Limits()) {
        Ok(DB::Open(Fixture(), path.string(), &db));
        Ok(SessionStore::Open(*db, path.string(), Sessions(), &sessions, [time = now] { return time->load(); }));
        Reset(limits);
    }
    void Reset(TransactionConfig limits) {
        manager.reset();
        Ok(TransactionManager::Open(*db, *sessions, limits, &manager, [time = now] { return time->load(); }));
    }
    SessionInfo Session(const std::string& principal = "alice") {
        SessionInfo info; Ok(sessions->Create(principal, 3600000, &info)); return info;
    }
    TransactionInfo Begin(const SessionInfo& session, bool pessimistic = false,
                          const std::string& principal = "alice", const std::string& name = {}) {
        TransactionInfo info;
        Ok(manager->Begin(principal, session.id, name, Writes(), Native(pessimistic), &info)); return info;
    }
    Status Write(const SessionInfo& session, const TransactionInfo& transaction, uint64_t operation,
                 TransactionMutation kind, Slice key, Slice value, TransactionWriteResult* result) {
        return manager->Write("alice", session.id, transaction.id, "", operation, kind, key, value, result);
    }
};

void StageAndCommit(const fs::path& path) {
    Env env(path); const auto session = env.Session();
    Ok(env.db->Put({}, "counter", "base")); Ok(env.db->Put({}, "snapshot", "old"));
    const auto tx = env.Begin(session);
    TransactionWriteResult stage;
    Ok(env.Write(session, tx, 1, TransactionMutation::Merge, "counter", "+1", &stage));
    Require(!stage.replayed && stage.recorded, "new stage was not recorded");
    Ok(env.Write(session, tx, 1, TransactionMutation::Merge, "counter", "+1", &stage));
    Require(stage.replayed && stage.recorded, "duplicate merge was not recognized");
    Require(env.Write(session, tx, 1, TransactionMutation::Merge, "counter", "+2", &stage).IsInvalidArgument(),
            "same operation accepted changed bytes");
    Require(!stage.recorded, "changed duplicate consumed an operation");
    Require(env.Write(session, tx, 3, TransactionMutation::Put, "gap", "value", &stage).IsInvalidArgument(),
            "staging number gap accepted");
    Ok(env.Write(session, tx, 2, TransactionMutation::Insert, "inserted", "first", &stage));
    Ok(env.Write(session, tx, 2, TransactionMutation::Insert, "inserted", "first", &stage));
    Require(stage.replayed, "duplicate insert reexecuted");
    Require(env.Write(session, tx, 3, TransactionMutation::Insert, "inserted", "second", &stage).IsInvalidArgument(),
            "duplicate-key insert accepted");
    Require(env.Write(session, tx, 3, TransactionMutation::Insert, "inserted", "second", &stage).IsInvalidArgument() && stage.replayed && stage.recorded,
            "failed staging result was not replayed");
    std::vector<uint8_t> bytes;
    Ok(env.manager->Get("alice", session.id, tx.id, "", "counter", false, &bytes));
    Require(std::string(bytes.begin(), bytes.end()) == "base+1", "duplicate merge changed private value twice");
    Require(Value(*env.db, "counter") == "base", "private value published before commit");
    Ok(env.db->Put({}, "snapshot", "new"));
    Ok(env.manager->Get("alice", session.id, tx.id, "", "snapshot", false, &bytes));
    Require(std::string(bytes.begin(), bytes.end()) == "old", "network transaction lost fixed snapshot");
    Require(!env.manager->Get("mallory", session.id, tx.id, "", "counter", false, &bytes).ok(), "foreign principal read transaction");
    Require(env.manager->Get("alice", session.id, tx.id, "other", "counter", false, &bytes).IsInvalidArgument(),
            "transaction namespace changed");
    TransactionScanOptions scan; scan.begin = "counter"; scan.end = "snapshot"; scan.reverse = true;
    scan.limit = 10; scan.max_response_bytes = 1024;
    std::vector<std::pair<std::string, std::string>> rows; TransactionScanResult summary;
    Ok(env.manager->Scan("alice", session.id, tx.id, "", scan, [&](Slice key, Slice value) {
        rows.emplace_back(key.ToString(), value.ToString()); return Status{};
    }, &summary));
    Require(rows == std::vector<std::pair<std::string, std::string>>{{"inserted", "first"}, {"counter", "base+1"}} &&
            summary.rows == 2 && !summary.limit_reached, "transaction scan lost bounds/private writes/reverse order");
    scan.max_response_bytes = 1;
    Require(env.manager->Scan("alice", session.id, tx.id, "", scan, [](Slice, Slice) { return Status{}; }, &summary).IsBusy(),
            "transaction scan ignored response byte budget");
    SessionResult committed;
    Ok(env.manager->Commit("alice", session.id, tx.id, "", 1, Writes(), &committed));
    Require(!committed.replayed && env.manager->Size() == 0 && Value(*env.db, "counter") == "base+1",
            "transaction commit failed to publish or retire");
    uint64_t before = 0, after = 0;
    Ok(env.db->GetWithSeq({}, "counter", &bytes, &before));
    Ok(env.manager->Commit("alice", session.id, tx.id, "default", 1, Writes(), &committed));
    Ok(env.db->GetWithSeq({}, "counter", &bytes, &after));
    Require(committed.replayed && !committed.outcome_uncertain && before == after,
            "commit receipt replay rewrote data");
    auto changed = Writes(); changed.sync = false;
    Require(env.manager->Commit("alice", session.id, tx.id, "", 1, changed, &committed).IsInvalidArgument(),
            "commit replay changed durability");
    NoNativeState(*env.db);
}

void ConflictsAndOwnership(const fs::path& path) {
    Env env(path); const auto session = env.Session(), other = env.Session();
    Ok(env.db->Put({}, "conflict", "initial"));
    const auto tx = env.Begin(session); TransactionWriteResult stage;
    Ok(env.Write(session, tx, 1, TransactionMutation::Put, "conflict", "private", &stage));
    std::vector<uint8_t> bytes;
    Require(env.manager->Get("alice", other.id, tx.id, "", "conflict", false, &bytes).IsInvalidArgument(),
            "foreign session accessed transaction");
    Ok(env.db->Put({}, "conflict", "external"));
    SessionResult result;
    Require(env.manager->Commit("alice", session.id, tx.id, "", 1, Writes(), &result).IsBusy(),
            "network commit ignored native conflict");
    Require(env.manager->Size() == 0 && Value(*env.db, "conflict") == "external", "conflict retained transaction or published data");
    Require(env.manager->Commit("alice", session.id, tx.id, "", 1, Writes(), &result).code() == Status::Code::kAborted,
            "failed commit transaction could execute again");
    const auto next = env.Begin(session);
    Ok(env.Write(session, next, 1, TransactionMutation::Put, "next", "committed", &stage));
    Ok(env.manager->Commit("alice", session.id, next.id, "", 1, Writes(), &result));
    TransactionInfo invalid;
    Require(env.manager->Begin("alice", session.id, SessionStore::kSessionCF, Writes(), Native(), &invalid).IsInvalidArgument(),
            "transaction acquired internal session namespace");
    auto slow = Native(); slow.lock_timeout_ms = Limits().max_lock_wait_ms + 1;
    Require(env.manager->Begin("alice", session.id, "", Writes(), slow, &invalid).IsInvalidArgument(), "unbounded lock timeout accepted");
    NoNativeState(*env.db);
}

void Budgets(const fs::path& path) {
    auto limits = Limits(); limits.max_transactions = 3;
    limits.max_transactions_per_principal = 2; limits.max_transactions_per_session = 1;
    Env env(path, limits);
    const auto first = env.Session(), second = env.Session(), third = env.Session();
    const auto bob = env.Session("bob"), carol = env.Session("carol");
    const auto a = env.Begin(first); (void)env.Begin(second); TransactionInfo rejected;
    Require(env.manager->Begin("alice", first.id, "", Writes(), Native(), &rejected).IsBusy(), "session count budget ignored");
    Require(env.manager->Begin("alice", third.id, "", Writes(), Native(), &rejected).IsBusy(), "principal count budget ignored");
    (void)env.Begin(bob, false, "bob");
    Require(env.manager->Begin("carol", carol.id, "", Writes(), Native(), &rejected).IsBusy(), "global transaction count ignored");
    Ok(env.manager->Abort("alice", first.id, a.id, ""));
    (void)env.Begin(third);
    env.manager->Stop(); NoNativeState(*env.db);

    limits = Limits(); limits.max_operations = 2; env.Reset(limits);
    const auto operations = env.Begin(first); TransactionWriteResult stage;
    Ok(env.Write(first, operations, 1, TransactionMutation::Put, "k", "v", &stage));
    Ok(env.Write(first, operations, 1, TransactionMutation::Put, "k", "v", &stage));
    std::vector<uint8_t> value;
    Ok(env.manager->Get("alice", first.id, operations.id, "", "k", false, &value));
    Require(env.Write(first, operations, 2, TransactionMutation::Put, "k", "w", &stage).IsBusy(), "operation budget ignored");
    Require(!stage.recorded, "rejected operation consumed its number");
    Ok(env.Write(first, operations, 1, TransactionMutation::Put, "k", "v", &stage));
    Require(stage.replayed, "budget exhaustion blocked an existing stage replay");
    Ok(env.manager->Abort("alice", first.id, operations.id, ""));

    limits = Limits();
    limits.max_bytes = std::string("alice").size() + first.id.size() + std::string("default").size() + 32 + 3;
    env.Reset(limits); const auto bytes = env.Begin(first);
    Ok(env.Write(first, bytes, 1, TransactionMutation::Put, "k", "v", &stage));
    Ok(env.Write(first, bytes, 1, TransactionMutation::Put, "k", "v", &stage));
    Require(env.Write(first, bytes, 2, TransactionMutation::Put, "k", "w", &stage).IsBusy(), "cumulative byte budget ignored");
    Ok(env.manager->Get("alice", first.id, bytes.id, "", "k", false, &value));
    Require(env.manager->Get("alice", first.id, bytes.id, "", "k", false, &value).IsBusy(), "read tracking byte budget ignored");
    Ok(env.manager->Abort("alice", first.id, bytes.id, "")); NoNativeState(*env.db);
}

void ExpiryAndConcurrency(const fs::path& path) {
    auto limits = Limits(); limits.max_idle_ms = 100; limits.max_lifetime_ms = 250;
    Env env(path, limits); const auto session = env.Session();
    Ok(env.db->Put({}, "held", "base"));
    const auto idle = env.Begin(session, true); TransactionWriteResult stage;
    Ok(env.Write(session, idle, 1, TransactionMutation::Put, "held", "private", &stage));
    WriteOptions no_wait; no_wait.no_slowdown = true;
    Require(env.db->Put(no_wait, "held", "blocked").IsBusy(), "pessimistic transaction did not own key");
    env.now->fetch_add(101); env.manager->SweepExpired();
    Require(env.manager->Size() == 0, "idle transaction survived expiry sweep");
    NoNativeState(*env.db); Ok(env.db->Put(no_wait, "held", "released"));
    const auto absolute = env.Begin(session, true);
    std::vector<uint8_t> value;
    for (unsigned i = 0; i != 3; ++i) {
        env.now->fetch_add(80);
        Ok(env.manager->Get("alice", session.id, absolute.id, "", "held", true, &value));
    }
    env.now->fetch_add(11); env.manager->SweepExpired();
    Require(env.manager->Size() == 0, "activity extended absolute transaction lifetime");
    NoNativeState(*env.db);
    const auto closed_session = env.Session();
    const auto closed = env.Begin(closed_session, true);
    Ok(env.Write(closed_session, closed, 1, TransactionMutation::Put, "held", "closed", &stage));
    Ok(env.sessions->Close("alice", closed_session.id)); env.manager->SweepExpired();
    NoNativeState(*env.db);

    const auto active = env.Begin(session, true), independent = env.Begin(session);
    Ok(env.Write(session, active, 1, TransactionMutation::Put, "held", "private", &stage));
    struct Gate { std::promise<void> entered, release; std::shared_future<void> released = release.get_future().share(); };
    auto gate = std::make_shared<Gate>();
    TransactionScanOptions options; options.limit = 1; options.max_response_bytes = 1024;
    auto scan = std::async(std::launch::async, [&] {
        TransactionScanResult result;
        return env.manager->Scan("alice", session.id, active.id, "", options, [gate](Slice, Slice) {
            gate->entered.set_value(); gate->released.wait(); return Status{};
        }, &result);
    });
    struct Release { std::shared_ptr<Gate> gate; bool done = false; ~Release() { if (!done) gate->release.set_value(); } } release{gate};
    Require(gate->entered.get_future().wait_for(5s) == std::future_status::ready, "scan did not reach held callback");
    Require(env.Write(session, active, 2, TransactionMutation::Put, "other", "value", &stage).IsBusy(), "concurrent transaction caller entered");
    Require(env.manager->Abort("alice", session.id, active.id, "").IsBusy(), "abort raced active scan");
    Ok(env.Write(session, independent, 1, TransactionMutation::Put, "independent", "value", &stage));
    env.manager->Stop();
    Require(env.manager->Size() == 0, "stop retained manager admission");
    gate->release.set_value(); release.done = true;
    const auto status = scan.get();
    Require(status.ok() || status.code() == Status::Code::kShutdownInProgress, "held scan returned unexpected status");
    NoNativeState(*env.db);
    TransactionInfo rejected;
    Require(env.manager->Begin("alice", session.id, "", Writes(), Native(), &rejected).code() == Status::Code::kShutdownInProgress,
            "stop admitted new transaction");
}

thread_local unsigned sweep_clock_calls = 0;
void StopDuringSweep(const fs::path& path) {
    Env env(path); const auto session = env.Session();
    env.manager.reset();
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    Ok(TransactionManager::Open(*env.db, *env.sessions, Limits(), &env.manager, [&] {
        // Only the controlled sweep sees expiry. On its second clock read it
        // owns the idle transaction mutex, just before retiring native state.
        if (sweep_clock_calls) {
            if (++sweep_clock_calls == 3) { entered.set_value(); released.wait(); }
            return uint64_t{100000};
        }
        return uint64_t{1000};
    }));
    const auto tx = env.Begin(session, true); TransactionWriteResult stage;
    Ok(env.Write(session, tx, 1, TransactionMutation::Put, "held", "private", &stage));
    std::future<void> sweep, stop;
    struct Release {
        std::promise<void>& promise; bool done = false;
        ~Release() { if (!done) promise.set_value(); }
    } cleanup{release};
    sweep = std::async(std::launch::async, [&] {
        sweep_clock_calls = 1; env.manager->SweepExpired(); sweep_clock_calls = 0;
    });
    Require(entered.get_future().wait_for(5s) == std::future_status::ready,
            "sweep did not reach the owned idle transaction");
    std::promise<void> stopping;
    stop = std::async(std::launch::async, [&] { stopping.set_value(); env.manager->Stop(); });
    stopping.get_future().wait();
    Require(stop.wait_for(100ms) == std::future_status::timeout,
            "Stop returned while expiry cleanup still owned idle native state");
    release.set_value(); cleanup.done = true;
    Require(sweep.wait_for(5s) == std::future_status::ready &&
            stop.wait_for(5s) == std::future_status::ready, "cleanup owners did not drain");
    sweep.get(); stop.get();
    Require(env.manager->Size() == 0, "Stop retained admission after sweep");
    NoNativeState(*env.db);
}

void CrashReplay(const fs::path& path) {
    int ids[2]; Require(pipe(ids) == 0, "cannot create crash identity pipe");
    std::cout.flush();
    const auto child = fork(); Require(child >= 0, "cannot fork transaction crash fixture");
    if (!child) {
        close(ids[0]);
        try {
            std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), path.string(), &db));
            std::unique_ptr<SessionStore> sessions; Ok(SessionStore::Open(*db, path.string(), Sessions(), &sessions));
            SessionInfo session; Ok(sessions->Create("alice", 3600000, &session));
            std::unique_ptr<TransactionManager> manager; Ok(TransactionManager::Open(*db, *sessions, Limits(), &manager));
            TransactionInfo tx; Ok(manager->Begin("alice", session.id, "", Writes(), Native(), &tx));
            TransactionWriteResult staged;
            Ok(manager->Write("alice", session.id, tx.id, "", 1, TransactionMutation::Merge, "counter", "once", &staged));
            const auto message = session.id + "\n" + tx.id + "\n";
            Require(write(ids[1], message.data(), message.size()) == static_cast<ssize_t>(message.size()), "cannot send crash identities");
            SessionResult committed; Ok(manager->Commit("alice", session.id, tx.id, "", 1, Writes(), &committed));
            ::_exit(0); // No orderly manager/DB shutdown or final flush.
        } catch (const std::exception& error) {
            std::cerr << "transaction crash child: " << error.what() << std::endl; ::_exit(2);
        }
    }
    close(ids[1]);
    int status = 0; Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                            "transaction crash fixture did not commit");
    std::string identities; char buffer[256];
    for (;;) {
        const auto count = read(ids[0], buffer, sizeof(buffer));
        Require(count >= 0, "cannot read crash identities");
        if (!count) break;
        identities.append(buffer, static_cast<size_t>(count));
    }
    close(ids[0]);
    const auto newline = identities.find('\n');
    Require(newline != std::string::npos && identities.back() == '\n', "invalid crash identities");
    const auto session = identities.substr(0, newline), tx = identities.substr(newline + 1, identities.size() - newline - 2);
    std::unique_ptr<DB> db; Ok(DB::Open(Fixture(), path.string(), &db));
    std::unique_ptr<SessionStore> sessions; Ok(SessionStore::Open(*db, path.string(), Sessions(), &sessions));
    std::unique_ptr<TransactionManager> manager; Ok(TransactionManager::Open(*db, *sessions, Limits(), &manager));
    Require(manager->Size() == 0 && Value(*db, "counter") == "once", "restart lost committed transaction data");
    std::vector<uint8_t> bytes; uint64_t before = 0, after = 0;
    Ok(db->GetWithSeq({}, "counter", &bytes, &before));
    SessionResult result; Ok(manager->Commit("alice", session, tx, "", 1, Writes(), &result));
    Ok(db->GetWithSeq({}, "counter", &bytes, &after));
    Require(result.replayed && !result.outcome_uncertain && before == after && Value(*db, "counter") == "once",
            "missing in-memory transaction prevented durable commit replay or applied Merge again");
    Require(manager->Commit("alice", session, tx, "", 2, Writes(), &result).code() == Status::Code::kAborted,
            "restart recreated an unknown transaction");
    manager.reset(); sessions.reset(); Ok(db->Close());
}
}

int main() {
    char pattern[] = "/tmp/axiom-server-transactions-XXXXXX";
    const auto* directory = mkdtemp(pattern); if (!directory) return 1;
    const fs::path root(directory);
    try {
        StageAndCommit(root / "stage");
        ConflictsAndOwnership(root / "conflicts");
        Budgets(root / "budgets");
        ExpiryAndConcurrency(root / "expiry");
        StopDuringSweep(root / "stop-sweep");
        CrashReplay(root / "crash");
        fs::remove_all(root);
        std::cout << "PASS bounded network transactions, staged retries, native cleanup and crash commit replay\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
