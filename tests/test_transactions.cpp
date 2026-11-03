#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "column_family_registry.h"
#include "version_retention.h"

#include <atomic>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace axiom {
struct TransactionTestPeer {
    static void Hook(DB& db, std::function<void()> hook) { db.SetTransactionValidationTestHook(std::move(hook)); }
    static void ActivationHook(DB& db, std::function<void(bool)> hook) {
        db.SetTransactionActivationTestHook(std::move(hook));
    }
};
}
namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
axiom::Options Options() {
    // The established column-family correctness fixture, not a benchmark profile.
    axiom::Options result;
    result.disable_wal = !axiom::test::feature_wal_enabled; result.memory_budget_bytes = 8u << 20;
    result.memtable_shards = 2; result.adaptive_memtable_shards = false;
    result.memtable_bytes = 256u << 10; result.flush_threads = 2;
    result.compaction_threads = 2; result.k_l0 = 2; result.k_general = 2; result.routing_bits = 12;
    return result;
}
std::unique_ptr<axiom::Transaction> Begin(axiom::DB& db, bool serializable = false) {
    std::unique_ptr<axiom::Transaction> result;
    axiom::TransactionOptions options; options.serializable = serializable;
    Ok(db.BeginTransaction({}, options, &result)); return result;
}
std::string Read(axiom::DB& db, const std::string& key) {
    std::vector<uint8_t> value; Ok(db.Get({}, key, &value)); return {value.begin(), value.end()};
}
void ConflictsAndSavepoints(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    auto empty = Begin(*db);
    Ok(db->Put({}, "cycle", "inserted")); Ok(db->Delete({}, "cycle")); Ok(db->Flush());
    for (size_t i = 0; i < 6; ++i) { Ok(db->Put({}, "unrelated" + std::to_string(i), "value")); Ok(db->Flush()); }
    Ok(empty->Put("cycle", "must-conflict"));
    Require(empty->Commit().IsBusy(), "empty snapshot missed an insert/delete cycle");
    Ok(empty->Rollback());
    Require(empty->Put("after", "rollback").code() == axiom::Status::Code::kAborted, "ended transaction reused");
    Ok(db->Put({}, "key", "initial"));
    auto a = Begin(*db), b = Begin(*db);
    Ok(a->Put("key", "a")); Ok(b->Put("key", "b"));
    Require(Read(*db, "key") == "initial", "private write published early");
    std::vector<uint8_t> value; Ok(a->Get("key", &value));
    Require(std::string(value.begin(), value.end()) == "a", "read-your-write failed");
    Ok(a->Commit()); Require(b->Commit().IsBusy(), "conflicting commits both succeeded"); Ok(b->Rollback());
    auto range = Begin(*db); Ok(range->Put("middle", "pending"));
    Ok(db->DeleteRange({}, "m", "n")); Require(range->Commit().IsBusy(), "range delete escaped conflict validation");
    Ok(range->Rollback());
    auto serial = Begin(*db, true); Ok(serial->Get("key", &value));
    Ok(db->Put({}, "key", "after")); Ok(serial->Put("different", "must-not-publish"));
    Require(serial->Commit().IsBusy(), "serializable point read was not validated"); Ok(serial->Rollback());
    auto ordinary = Begin(*db); Ok(ordinary->Get("key", &value));
    Ok(db->Put({}, "key", "later")); Ok(ordinary->Put("different", "allowed")); Ok(ordinary->Commit());
    auto update = Begin(*db); Require(update->GetForUpdate("missing", &value).IsNotFound(), "missing read mismatch");
    Ok(db->Put({}, "missing", "created")); Require(update->Commit().IsBusy(), "GetForUpdate did not validate absence");
    Ok(update->Rollback());
    auto save = Begin(*db); Ok(save->Put("saved", "one")); Ok(save->SetSavePoint());
    Ok(save->Delete("saved")); Ok(save->Put("discarded", "two")); Ok(save->RollbackToSavePoint());
    Require(save->RollbackToSavePoint().IsNotFound(), "missing savepoint accepted"); Ok(save->Commit());
    Require(Read(*db, "saved") == "one" && db->Get({}, "discarded", &value).IsNotFound(), "savepoint restored wrong writes");
    auto snapshot = Begin(*db); Ok(db->Put({}, "key", "latest")); Ok(snapshot->Get("key", &value));
    Require(std::string(value.begin(), value.end()) == "later", "transaction read lost its snapshot");
    Ok(snapshot->Rollback());
    auto closed = Begin(*db); Ok(db->Close()); db.reset();
    Require(closed->Get("key", &value).code() == axiom::Status::Code::kShutdownInProgress &&
            closed->Commit().code() == axiom::Status::Code::kShutdownInProgress, "closed DB retained writable transaction");
    Ok(closed->Rollback());
    axiom::VersionRetention initial({0});
    Require(!initial.CanDropTombstone(1, UINT64_MAX), "zero boundary discarded conflict history");
}
void IteratorsAndFamilies(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> family; Ok(db->CreateColumnFamily("other", {}, &family));
    for (const auto& key : {"", "a", "b", "d", "prefix-a", "prefix-b", "z"}) Ok(db->Put({}, key, "old"));
    Ok(db->Flush());
    auto tx = Begin(*db);
    Ok(tx->Put("a", "new")); Ok(tx->Delete("b")); Ok(tx->Put("c", "added"));
    Ok(tx->Put(*family, "a", "family"));
    std::map<std::string, std::string> expected{{"", "old"}, {"a", "new"}, {"c", "added"},
        {"d", "old"}, {"prefix-a", "old"}, {"prefix-b", "old"}, {"z", "old"}};
    auto iterator = tx->NewIterator(); iterator->SeekToFirst();
    for (const auto& [key, value] : expected) {
        Require(iterator->Valid() && iterator->key().ToString() == key && iterator->value().ToString() == value,
                "forward transaction overlay mismatch"); iterator->Next();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "forward overlay overrun");
    iterator->SeekToLast();
    for (auto it = expected.rbegin(); it != expected.rend(); ++it) {
        Require(iterator->Valid() && iterator->key().ToString() == it->first && iterator->value().ToString() == it->second,
                "reverse transaction overlay mismatch"); iterator->Prev();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "reverse overlay overrun");
    iterator->Seek("b"); Require(iterator->key().ToString() == "c", "seek ignored pending deletion");
    iterator->Prev(); Require(iterator->key().ToString() == "a", "direction change duplicated current key");
    iterator->Next(); Require(iterator->key().ToString() == "c", "forward direction change failed");
    axiom::ReadOptions bounds; bounds.iterate_lower_bound = "a"; bounds.iterate_upper_bound = "d";
    auto bounded = tx->NewIterator(bounds); bounded->SeekToLast();
    Require(bounded->key().ToString() == "c", "overlay upper bound escaped");
    bounded->Prev(); Require(bounded->key().ToString() == "a", "overlay lower bound lost");
    bounded->Prev(); Require(!bounded->Valid(), "overlay crossed lower bound");
    bounds = {}; bounds.prefix_same_as_start = true;
    auto prefix = tx->NewIterator(bounds); prefix->Seek("prefix-");
    Require(prefix->key().ToString() == "prefix-a", "prefix seek failed");
    prefix->Next(); Require(prefix->key().ToString() == "prefix-b", "prefix next failed");
    prefix->Prev(); Require(prefix->key().ToString() == "prefix-a", "prefix lost on direction change");
    prefix->Next(); prefix->Next(); Require(!prefix->Valid(), "prefix escaped");
    auto retained = tx->NewIterator(); Ok(tx->Put("c", "changed-after-iterator"));
    retained->Seek("c"); Require(retained->value().ToString() == "added", "iterator view was not fixed at creation");
    Ok(tx->Commit()); retained->Seek("c"); Require(retained->value().ToString() == "added", "commit invalidated iterator view");
    std::vector<uint8_t> value; Ok(db->Get({}, *family, "a", &value));
    Require(std::string(value.begin(), value.end()) == "family" && Read(*db, "a") == "new", "cross-family commit mismatch");
    auto phantom = Begin(*db, true); auto scan = phantom->NewIterator(); scan->Seek("absent");
    Ok(db->Put({}, "new-phantom", "value")); Require(phantom->Commit().IsBusy(), "serializable scan missed phantom");
    Ok(phantom->Rollback());
    auto dropped = Begin(*db); Ok(dropped->Put(*family, "x", "value")); Ok(db->DropColumnFamily(*family));
    Require(dropped->Commit().IsInvalidArgument(), "transaction published into dropped family");
}
void ConcurrentValidation(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "counter", "0"));
    std::atomic<bool> failed{false};
    std::vector<std::thread> threads;
    for (size_t t = 0; t < 4; ++t) threads.emplace_back([&] {
        try {
            for (size_t n = 0; n < 12; ++n) for (;;) {
                auto tx = Begin(*db); std::vector<uint8_t> value; Ok(tx->Get("counter", &value));
                Ok(tx->Put("counter", std::to_string(std::stoul(std::string(value.begin(), value.end())) + 1)));
                const auto status = tx->Commit(); if (status.ok()) break;
                Require(status.IsBusy(), "conditional increment failed unexpectedly");
            }
        } catch (...) { failed = true; }
    });
    for (auto& thread : threads) thread.join();
    Require(!failed && Read(*db, "counter") == "48", "concurrent commits lost updates");
    Ok(db->Flush());
    auto pending = Begin(*db); Ok(pending->Put("counter", "paused"));
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    std::atomic<bool> hold_once{true};
    axiom::TransactionTestPeer::Hook(*db, [&] {
        if (hold_once.exchange(false)) { entered.set_value(); released.wait(); }
    });
    auto commit = std::async(std::launch::async, [&] { return pending->Commit(); });
    entered.get_future().wait();
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    const auto blocked = db->Put(no_wait, "counter", "must-wait");
    auto read = std::async(std::launch::async, [&] { return Read(*db, "counter"); });
    const auto prefix = axiom::ColumnFamilyRegistry::Prefix(0);
    const auto stripe = [&](const std::string& key) { return std::hash<std::string_view>{}(prefix + key) % 256; };
    std::string independent = "independent";
    // Deliberately collide under the removed implementation: ownership must
    // depend on the complete key, never its former stripe number.
    while (stripe(independent) != stripe("counter")) independent.push_back('x');
    auto write = std::async(std::launch::async, [&] { return db->Put({}, independent, "free"); });
    auto another = std::async(std::launch::async, [&] {
        auto transaction = Begin(*db);
        Ok(transaction->Put("another-transaction", "independent"));
        return transaction->Commit();
    });
    const bool read_ready = read.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool write_ready = write.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool transaction_ready = another.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    release.set_value(); Ok(commit.get());
    const auto current = read.get(); const auto progress = write.get();
    axiom::TransactionTestPeer::Hook(*db, {});
    const auto independent_commit = another.get();
    Require(blocked.IsBusy() && read_ready && write_ready && transaction_ready &&
            current == "48" && progress.ok() && independent_commit.ok(),
            "key validation blocked independent starts/writes or allowed a conflicting write");
    Require(Read(*db, "counter") == "paused", "paused commit lost atomic publication");
    uint64_t locks = 1;
    Require(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0,
            "optimistic commit retained per-key lock state");
}

void ConcurrentFirstActivation(const std::string& path) {
    using namespace std::chrono_literals;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "before-activation", "retained"));
    constexpr size_t callers = 4; // Small concurrency fixture, not engine capacity.
    std::atomic<size_t> arrivals{0}, exclusive_activations{0};
    std::promise<void> all_arrived, release;
    auto arrived = all_arrived.get_future();
    auto released = release.get_future().share();
    axiom::TransactionTestPeer::ActivationHook(*db, [&](bool exclusive) {
        if (exclusive) { ++exclusive_activations; return; }
        if (arrivals.fetch_add(1) + 1 == callers) all_arrived.set_value();
        released.wait(); // Every caller must see false before any can activate.
    });
    std::vector<std::future<void>> starting;
    for (size_t i = 0; i < callers; ++i) starting.push_back(std::async(std::launch::async, [&, i] {
        auto tx = Begin(*db);
        std::vector<uint8_t> value;
        Ok(tx->Get("before-activation", &value));
        Require(std::string(value.begin(), value.end()) == "retained", "activation lost an earlier write");
        Ok(tx->Put("independent-" + std::to_string(i), "committed"));
        Ok(tx->Commit());
    }));
    const bool simultaneous = arrived.wait_for(5s) == std::future_status::ready;
    release.set_value(); // Never leave test-owned waits held after failure.
    for (auto& start : starting) start.get();
    axiom::TransactionTestPeer::ActivationHook(*db, {});
    Require(simultaneous && exclusive_activations.load() == 1,
            "concurrent first transactions queued redundant exclusive activation requests");
    for (size_t i = 0; i < callers; ++i)
        Require(Read(*db, "independent-" + std::to_string(i)) == "committed", "first caller failed to commit");
}

void RecentValidation(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "old", "before")); Ok(db->Put({}, "mixed", "before")); Ok(db->Flush());
    auto transaction = Begin(*db, true);
    std::vector<uint8_t> value; Ok(transaction->GetForUpdate("old", &value));
    Ok(transaction->Put("old", "after"));
    std::string stats;
    Require(db->GetProperty("axiom.stats", &stats), "read counters unavailable");
    const auto probes = nlohmann::json::parse(stats).at("probes").get<uint64_t>();
    Ok(transaction->Commit());
    Require(db->GetProperty("axiom.stats", &stats) &&
            nlohmann::json::parse(stats).at("probes").get<uint64_t>() == probes,
            "validation probed a run entirely older than its snapshot");
    auto stale = Begin(*db), unchanged = Begin(*db);
    Ok(stale->Put("old", "must-conflict")); Ok(unchanged->Put("mixed", "valid"));
    Ok(db->Delete({}, "old")); Ok(db->Put({}, "newer-unrelated", "value")); Ok(db->Flush());
    Require(stale->Commit().IsBusy(), "sequence pruning missed a flushed deletion");
    Ok(stale->Rollback()); Ok(unchanged->Commit());
    auto absent = Begin(*db);
    Require(absent->GetForUpdate("range-key", &value).IsNotFound(), "range test key exists");
    Ok(db->DeleteRange({}, "range-", "range-z")); Ok(db->Flush());
    Require(absent->Commit().IsBusy(), "sequence pruning missed a range-only mutation");
    Ok(absent->Rollback());
    uint64_t locks = 1;
    Require(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0,
            "conflicting commit retained key lock state");
}
std::unique_ptr<axiom::Transaction> Pessimistic(axiom::DB& db, int64_t timeout = 1000) {
    axiom::TransactionOptions options;
    options.mode = axiom::TransactionOptions::Mode::kPessimistic; options.lock_timeout_ms = timeout;
    std::unique_ptr<axiom::Transaction> result; Ok(db.BeginTransaction({}, options, &result)); return result;
}
void WaitForLockWaiter(axiom::DB& db) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    uint64_t waiters = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        Require(db.GetIntProperty("axiom.transaction-lock-waiters", &waiters), "waiter property unavailable");
        if (waiters) return;
        std::this_thread::yield();
    }
    throw std::runtime_error("transaction wait edge did not appear");
}
void PessimisticOwnership(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "a", "old-a")); Ok(db->Put({}, "b", "old-b"));
    auto a = Pessimistic(*db), b = Pessimistic(*db, 0);
    std::vector<uint8_t> value; Ok(a->GetForUpdate("a", &value));
    Require(b->Put("a", "timeout").IsTimedOut(), "pessimistic write did not time out");
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    Require(db->Put(no_wait, "a", "outside").IsBusy(), "ordinary put bypassed transaction lock");
    Require(db->DeleteRange(no_wait, "a", "c").IsBusy(), "ordinary range bypassed transaction lock");
    axiom::WriteBatch batch; Ok(batch.Put("b", "partial")); Ok(batch.Delete("a"));
    Require(db->Write(no_wait, batch).IsBusy() && Read(*db, "b") == "old-b", "locked batch had partial effects");
    Ok(a->Put("a", "committed")); Ok(a->SetSavePoint()); Ok(a->Put("b", "discarded"));
    Ok(a->RollbackToSavePoint());
    Require(db->Put(no_wait, "b", "outside").IsBusy(), "savepoint rollback released a held lock early");
    Ok(a->Commit()); Ok(b->Rollback());
    Require(Read(*db, "a") == "committed" && Read(*db, "b") == "old-b", "pessimistic commit mismatch");
    uint64_t locks = 999;
    Require(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0, "commit leaked transaction locks");
    auto optimistic = Begin(*db), holder = Pessimistic(*db);
    Ok(optimistic->Put("b", "optimistic")); Ok(holder->Put("b", "holder"));
    auto committing = std::async(std::launch::async, [&] { return optimistic->Commit(); });
    WaitForLockWaiter(*db); Ok(holder->Commit());
    Require(committing.get().IsBusy(), "optimistic commit ignored pessimistic update after waiting");
    Ok(optimistic->Rollback());
    auto first = Pessimistic(*db, 5000), second = Pessimistic(*db, 5000);
    Ok(first->Put("a", "first-a")); Ok(second->Put("b", "second-b"));
    auto waiting = std::async(std::launch::async, [&] { return first->Put("b", "first-b"); });
    WaitForLockWaiter(*db);
    const auto deadlock = second->Put("a", "second-a");
    Require(deadlock.code() == axiom::Status::Code::kAborted, "transaction deadlock was not detected");
    Ok(waiting.get()); Ok(first->Commit());
    Require(second->Commit().code() == axiom::Status::Code::kAborted &&
            Read(*db, "a") == "first-a" && Read(*db, "b") == "first-b", "deadlock victim retained effects or locks");
    auto retained = Pessimistic(*db, 5000); Ok(retained->Put("a", "private"));
    auto blocked = std::async(std::launch::async, [&] { return db->Put({}, "a", "waiting"); });
    WaitForLockWaiter(*db); Ok(db->Close());
    Require(blocked.get().code() == axiom::Status::Code::kShutdownInProgress,
            "close deadlocked with a lock waiter or allowed a late write");
    db.reset(); Ok(retained->Rollback());
}
void UntrackedWrites(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    const auto& family = db->DefaultColumnFamily();
    const auto put = [&](axiom::Transaction& tx, std::vector<std::string> keys, std::vector<std::string> values) {
        std::vector<axiom::Slice> k(keys.begin(), keys.end()), v(values.begin(), values.end());
        return tx.PutUntracked(family, k.data(), v.data(), k.size());
    };
    Require(Begin(*db)->PutUntracked(family, nullptr, nullptr, 1).IsInvalidArgument(), "null untracked writes accepted");
    // Published atomically with the ordinary writes, invisible to the writer before Commit.
    auto tx = Begin(*db);
    Ok(tx->Put("row", "r1")); Ok(put(*tx, {"entry1", "entry2"}, {"e1", "e2"}));
    std::vector<uint8_t> value;
    Require(tx->Get("entry1", &value).IsNotFound(), "untracked write visible before commit");
    Ok(tx->Commit());
    Require(Read(*db, "row") == "r1" && Read(*db, "entry1") == "e1" && Read(*db, "entry2") == "e2", "untracked writes not published");
    // Rollback and savepoints discard them like ordinary writes.
    tx = Begin(*db); Ok(put(*tx, {"dropped"}, {"x"})); Ok(tx->Rollback());
    Require(db->Get({}, "dropped", &value).IsNotFound(), "rolled-back untracked write published");
    tx = Begin(*db); Ok(put(*tx, {"kept"}, {"k"})); Ok(tx->SetSavePoint());
    Ok(put(*tx, {"undone"}, {"u"})); Ok(tx->RollbackToSavePoint()); Ok(put(*tx, {"after"}, {"a"})); Ok(tx->Commit());
    Require(Read(*db, "kept") == "k" && Read(*db, "after") == "a" && db->Get({}, "undone", &value).IsNotFound(),
            "savepoint rollback did not restore untracked writes");
    // The key itself is neither locked nor validated: a racing commit does not abort it.
    auto late = Begin(*db); Ok(put(*late, {"entry3"}, {"late"}));
    Ok(db->Put({}, "entry3", "racing"));
    Ok(late->Commit()); Require(Read(*db, "entry3") == "late", "untracked write was validated or lost");
    // A tracked source key still owns the batch: its conflict discards the untracked writes too.
    auto derived = Begin(*db); Ok(derived->TrackForUpdate(family, "row")); Ok(put(*derived, {"entry4"}, {"e4"}));
    Ok(db->Put({}, "row", "r2"));
    Require(derived->Commit().IsBusy(), "tracked conflict did not abort untracked writes"); Ok(derived->Rollback());
    Require(db->Get({}, "entry4", &value).IsNotFound(), "aborted batch published an untracked write");
    if (axiom::test::feature_wal_enabled) {
        Ok(db->Close()); db.reset(); Ok(axiom::DB::Open(Options(), path, &db));
        Require(Read(*db, "entry1") == "e1" && Read(*db, "entry3") == "late", "untracked writes lost on reopen");
    }
    Ok(db->Close());
}
void BatchedTracking(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    const auto& family = db->DefaultColumnFamily();
    const auto track = [&](axiom::Transaction& tx, std::vector<std::string> keys) {
        std::vector<axiom::Slice> k(keys.begin(), keys.end());
        return tx.TrackForUpdate(family, k.data(), k.size());
    };
    Require(Begin(*db)->TrackForUpdate(family, nullptr, 1).IsInvalidArgument(), "null tracked keys accepted");
    for (const auto* key : {"t1", "t2", "t3"}) Ok(db->Put({}, key, "old"));
    // Each batched key conflicts exactly as a single TrackForUpdate, including repeats and absent keys.
    auto quiet = Begin(*db); Ok(track(*quiet, {"t1", "t2", "t2", "absent"})); Ok(quiet->Put("w", "quiet")); Ok(quiet->Commit());
    for (const auto* racing : {"t1", "t3", "absent"}) {
        auto tx = Begin(*db); Ok(track(*tx, {"t1", "t2"})); Ok(track(*tx, {"t3", "absent"})); Ok(tx->Put("w", racing));
        Ok(db->Put({}, racing, "new"));
        Require(tx->Commit().IsBusy(), "batched tracked key missed a racing commit"); Ok(tx->Rollback());
    }
    Require(Read(*db, "w") == "quiet", "conflicting batch published its write");
    // A tracked key that is also written keeps the write's ordinary ownership.
    auto both = Begin(*db); Ok(track(*both, {"t2"})); Ok(both->Put("t2", "both")); Ok(both->Commit());
    Require(Read(*db, "t2") == "both", "tracked and written key not published");
    // Pessimistic transactions own every batched key when it is tracked.
    auto holder = Pessimistic(*db, 0); Ok(track(*holder, {"t1", "t3"}));
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    Require(db->Put(no_wait, "t3", "outside").IsBusy(), "batched pessimistic tracking did not own its keys");
    auto blocked = Pessimistic(*db, 0);
    Require(!track(*blocked, {"t2", "t3"}).ok(), "conflicting batched tracking was granted");
    Ok(blocked->Rollback()); Ok(holder->Commit());
    Ok(db->Put(no_wait, "t3", "released"));
    uint64_t locks = 999;
    Require(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0, "batched tracking leaked locks");
    Ok(db->Close());
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-transactions-" + std::to_string(getpid()));
    try {
        ConflictsAndSavepoints((root / "conflicts").string());
        IteratorsAndFamilies((root / "iterators").string());
        ConcurrentValidation((root / "concurrent").string());
        ConcurrentFirstActivation((root / "first-activation").string());
        RecentValidation((root / "recent").string());
        PessimisticOwnership((root / "pessimistic").string());
        UntrackedWrites((root / "untracked").string());
        BatchedTracking((root / "batched-tracking").string());
        std::cout << "PASS transaction conflicts, snapshots, overlays, families, savepoints, untracked writes, batched tracking and concurrent validation\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
