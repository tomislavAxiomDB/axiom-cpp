#include "support/feature_wal_mode.h"
#include "axiom/db.h"
#include "uring_read.h"
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <thread>
#include <unistd.h>

namespace {
void Require(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
class Clock final : public axiom::Clock {
public:
    std::atomic<uint64_t> now{100000000};
    uint64_t NowMicros() const noexcept override { return now.load(); }
};
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "transaction-batch.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer,
                              std::vector<uint8_t>* out) const override {
        out->clear();
        if (!older.empty()) out->insert(out->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) out->insert(out->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                           std::vector<uint8_t>* out) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
    }
};
axiom::Options Options() {
    // Established transaction correctness fixture, not representative settings.
    axiom::Options o; o.disable_wal = !axiom::test::feature_wal_enabled; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    o.merge_operators["default"] = std::make_shared<Append>(); return o;
}
std::unique_ptr<axiom::Transaction> Begin(axiom::DB& db, bool serializable = false) {
    axiom::TransactionOptions options; options.serializable = serializable;
    std::unique_ptr<axiom::Transaction> result; Ok(db.BeginTransaction({}, options, &result)); return result;
}
using Model = std::map<std::string, std::string>;
void Check(axiom::Transaction& tx, const std::vector<std::string>& owned, const Model& model,
           bool for_update = false) {
    std::vector<axiom::Slice> keys; for (const auto& key : owned) keys.emplace_back(key);
    std::vector<std::vector<uint8_t>> values(keys.size(), std::vector<uint8_t>{255});
    std::vector<axiom::Status> statuses(keys.size());
    Ok(for_update ? tx.MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()) :
                    tx.MultiGet(keys.data(), keys.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto found = model.find(owned[i]);
        Require(found == model.end() ? statuses[i].IsNotFound() : statuses[i].ok(), "batch presence differs from model");
        Require(found == model.end() ? values[i].empty() :
                std::string(values[i].begin(), values[i].end()) == found->second, "batch bytes differ from model");
        std::vector<uint8_t> scalar; const auto status = tx.Get(keys[i], &scalar);
        Require(status.code() == statuses[i].code() && scalar == values[i], "batch differs from repeated snapshot Get");
    }
}
void SnapshotsAndOverlay(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Model initial; std::vector<std::string> keys;
    // Cross multiple existing submission windows without adding an engine limit.
    for (size_t i = 0; i < 2 * axiom::UringRead::BatchWindow() + 7; ++i) {
        const auto key = "row/" + std::to_string(10000 + i);
        initial[key] = std::string(1024, char('a' + i % 26)); keys.push_back(key);
    }
    initial[""] = ""; initial["merge"] = "base"; initial["deleted"] = "old";
    for (const auto& [key, value] : initial) Ok(db->Put({}, key, value));
    Ok(db->Flush());
    auto old = Begin(*db); auto private_tx = Begin(*db);
    Ok(db->Put({}, keys[0], "after snapshot")); Ok(db->Delete({}, keys[1]));
    Ok(db->Put({}, "missing", "after snapshot")); Ok(db->Flush());
    keys.insert(keys.end(), {"", "merge", "deleted", "missing", "private", keys[0]});
    auto model = initial;
    Ok(private_tx->Put(keys[2], "")); model[keys[2]] = "";
    Ok(private_tx->Delete("deleted")); model.erase("deleted");
    Ok(private_tx->Put("private", "own")); model["private"] = "own";
    Ok(private_tx->Merge("merge", "-private")); model["merge"] += "-private";
    Ok(private_tx->Merge("merge-missing", "operand")); model["merge-missing"] = "operand";
    keys.push_back("merge-missing");
    std::string text; Require(db->GetProperty("axiom.read-service", &text), "read counters unavailable");
    const auto before = nlohmann::json::parse(text);
    std::vector<axiom::Slice> slices; for (const auto& key : keys) slices.emplace_back(key);
    std::vector<std::vector<uint8_t>> values(keys.size()); std::vector<axiom::Status> statuses(keys.size());
    Ok(old->MultiGetForUpdate(slices.data(), slices.size(), values.data(), statuses.data()));
    Require(db->GetProperty("axiom.read-service", &text), "read counters unavailable");
    const auto after = nlohmann::json::parse(text);
    const auto waves = after["scan_device_ops"].get<uint64_t>() - before["scan_device_ops"].get<uint64_t>();
    Require(waves > 0 && waves < keys.size() / 2, "batch did not group independent cold disk reads");
    std::cout << "independent-keys=" << keys.size() << " device-waves=" << waves << '\n';
    Check(*old, keys, initial); Check(*private_tx, keys, model, true);
    Ok(private_tx->SetSavePoint()); Ok(private_tx->Put("private", "discarded"));
    Ok(private_tx->RollbackToSavePoint()); Check(*private_tx, keys, model, true);
    Ok(old->Rollback()); Ok(private_tx->Rollback());
    Ok(old->MultiGet(nullptr, 0, nullptr, nullptr));
    Ok(old->MultiGetForUpdate(nullptr, 0, nullptr, nullptr));
    Require(old->MultiGetForUpdate(slices.data(), slices.size(), values.data(), statuses.data()).code() ==
                axiom::Status::Code::kAborted, "ended transaction accepted a batch");
    for (size_t i = 0; i < keys.size(); ++i) Require(values[i].empty() && statuses[i].code() ==
        axiom::Status::Code::kAborted, "ended batch retained stale values/status");
    // A memory merge dominates disk recency but still needs its older disk
    // base. Bypassing point routing must not return the raw operand.
    Ok(db->Merge({}, "merge", "-committed"));
    auto merged = Begin(*db);
    Check(*merged, {"merge"}, {{"merge", "base-committed"}});
    Ok(db->Flush());
    Check(*merged, {"merge"}, {{"merge", "base-committed"}});
    Ok(merged->Rollback());
    Ok(db->Close());
}
void FamiliesAndErrors(const std::string& path) {
    std::unique_ptr<axiom::DB> db, other;
    Ok(axiom::DB::Open(Options(), path, &db)); Ok(axiom::DB::Open(Options(), path + "-other", &other));
    std::unique_ptr<axiom::ColumnFamilyHandle> family;
    Ok(db->CreateColumnFamily("other", {}, &family));
    Ok(db->Put({}, "same", "default")); Ok(db->Put({}, *family, "same", "family"));
    auto tx = Begin(*db); Ok(tx->Put(*family, "same", "private-family"));
    std::array<axiom::Slice, 6> keys{"same", "same", "same", "same", "same", axiom::Slice(nullptr, 1)};
    const std::array<const axiom::ColumnFamilyHandle*, 6> families{
        &db->DefaultColumnFamily(), family.get(), nullptr, &other->DefaultColumnFamily(),
        &db->DefaultColumnFamily(), &db->DefaultColumnFamily()};
    std::array<std::vector<uint8_t>, 6> values; std::array<axiom::Status, 6> statuses;
    Ok(tx->MultiGetForUpdate(families.data(), keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].ok() && std::string(values[0].begin(), values[0].end()) == "default" &&
            statuses[1].ok() && std::string(values[1].begin(), values[1].end()) == "private-family" &&
            statuses[4].ok() && values[4] == values[0], "family/private/duplicate batch changed bytes");
    for (size_t i : {2u, 3u, 5u}) Require(statuses[i].IsInvalidArgument() && values[i].empty(),
        "per-key invalid family/key contaminated independent results");
    Require(tx->MultiGet(nullptr, 1, values.data(), statuses.data()).IsInvalidArgument() &&
            tx->MultiGet(keys.data(), 1, nullptr, statuses.data()).IsInvalidArgument() &&
            tx->MultiGet(keys.data(), 1, values.data(), nullptr).IsInvalidArgument(), "null batch array accepted");
    Require(tx->MultiGetForUpdate(nullptr, 1, values.data(), statuses.data()).IsInvalidArgument() &&
            tx->MultiGetForUpdate(keys.data(), 1, nullptr, statuses.data()).IsInvalidArgument() &&
            tx->MultiGetForUpdate(keys.data(), 1, values.data(), nullptr).IsInvalidArgument(), "null update batch array accepted");
    Ok(db->DropColumnFamily(*family));
    Ok(tx->MultiGetForUpdate(families.data(), keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[1].IsInvalidArgument() && statuses[0].ok(), "dropped family escaped batch validation");
    Ok(db->Close()); db.reset();
    Require(tx->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()).code() ==
            axiom::Status::Code::kShutdownInProgress, "closed DB retained readable batch");
    for (const auto& value : values) Require(value.empty(), "closed batch retained stale bytes");
    Ok(tx->Rollback()); Ok(other->Close());
}
void Serializable(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "read", "old"));
    for (bool absent : {false, true}) {
        auto tx = Begin(*db, true);
        const std::array<axiom::Slice, 2> keys{"read", "absent"};
        std::array<std::vector<uint8_t>, 2> values; std::array<axiom::Status, 2> statuses;
        Ok(tx->MultiGet(keys.data(), keys.size(), values.data(), statuses.data()));
        Require(statuses[0].ok() && statuses[1].IsNotFound(), "serializable batch initial state mismatch");
        Ok(db->Put({}, absent ? "absent" : "read", "concurrent")); Ok(db->Flush());
        Ok(tx->Put("disjoint", "must-not-publish"));
        Require(tx->Commit().IsBusy(), "serializable batch failed to validate a read or absence");
        Ok(tx->Rollback());
    }
    std::vector<uint8_t> value;
    Require(db->Get({}, "disjoint", &value).IsNotFound(), "failed batch transaction leaked writes");
    auto snapshot = Begin(*db);
    Check(*snapshot, {"read", "absent"}, {{"read", "concurrent"}, {"absent", "concurrent"}});
    Ok(db->Put({}, "read", "later")); Ok(snapshot->Commit()); // Ordinary snapshot reads do not add validation.
    Ok(db->Close());
}
void UpdateValidation(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    for (bool absent : {false, true}) {
        const std::string key = absent ? "absent-update" : "present-update";
        if (!absent) Ok(db->Put({}, key, "before"));
        auto tx = Begin(*db); // Update validation is required without serializable reads.
        Ok(tx->SetSavePoint());
        const std::array<axiom::Slice, 2> keys{key, key};
        std::array<std::vector<uint8_t>, 2> values; std::array<axiom::Status, 2> statuses;
        Ok(tx->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data()));
        for (const auto& status : statuses)
            Require(absent ? status.IsNotFound() : status.ok(), "update read initial state mismatch");
        Ok(tx->RollbackToSavePoint()); // Rolling back writes must not forget a validation dependency.
        Ok(db->Put({}, key, "after")); Ok(db->Flush());
        Ok(tx->Put("must-not-publish", "private"));
        Require(tx->Commit().IsBusy(), "update batch failed to validate existing or absent key");
        Ok(tx->Rollback());
    }
    std::vector<uint8_t> value;
    Require(db->Get({}, "must-not-publish", &value).IsNotFound(), "failed update batch leaked writes");
    Ok(db->Close());
}
std::unique_ptr<axiom::Transaction> Pessimistic(axiom::DB& db, int64_t timeout = 1000,
                                              bool no_wait = false) {
    axiom::TransactionOptions options; options.mode = axiom::TransactionOptions::Mode::kPessimistic;
    options.lock_timeout_ms = timeout;
    axiom::WriteOptions writes; writes.no_slowdown = no_wait;
    std::unique_ptr<axiom::Transaction> tx; Ok(db.BeginTransaction(writes, options, &tx)); return tx;
}
void WaitForLockWaiter(axiom::DB& db) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        uint64_t waiters = 0;
        Require(db.GetIntProperty("axiom.transaction-lock-waiters", &waiters), "lock waiter count unavailable");
        if (waiters) return;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("batch update read did not reach lock wait boundary");
}
void PessimisticOwnership(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "held", "before"));
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    auto owner = Pessimistic(*db); Ok(owner->Put("private", "own")); Ok(owner->SetSavePoint());
    Check(*owner, {"held", "absent", "held", "private"}, {{"held", "before"}, {"private", "own"}}, true);
    Ok(owner->RollbackToSavePoint());
    Require(db->Put(no_wait, "held", "blocked").IsBusy() &&
            db->Put(no_wait, "absent", "blocked").IsBusy() &&
            db->Put(no_wait, "private", "blocked").IsBusy(), "update batch did not retain exact key locks");
    Ok(db->Put(no_wait, "independent", "allowed"));
    Ok(owner->Rollback());
    Ok(db->Put(no_wait, "absent", "now allowed"));
    uint64_t locks = 1;
    Require(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0, "rollback leaked batch key locks");

    owner = Pessimistic(*db); std::vector<uint8_t> scalar; Ok(owner->GetForUpdate("held", &scalar));
    const std::array<axiom::Slice, 2> keys{"free", "held"};
    std::array<std::vector<uint8_t>, 2> values; std::array<axiom::Status, 2> statuses;
    for (bool immediate : {false, true}) {
        auto contender = Pessimistic(*db, immediate ? 1000 : 0, immediate);
        for (auto& value : values) value = {255};
        const auto status = contender->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data());
        Require(immediate ? status.IsBusy() : status.IsTimedOut(), "batch lock failure lost timeout/no-wait status");
        for (size_t i = 0; i < keys.size(); ++i)
            Require(values[i].empty() && statuses[i].code() == status.code(), "failed lock batch retained stale output");
        // Requests in this one I/O window are installed together, after all are available.
        Ok(db->Put(no_wait, "free", "not partially locked"));
        Ok(contender->Put("still-usable", "private")); Ok(contender->Rollback());
    }
    Ok(owner->Rollback()); Ok(db->Close());
}
void PessimisticWaits(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    Ok(db->Put({}, "held", "before"));
    auto owner = Pessimistic(*db); auto waiter = Pessimistic(*db, 5000);
    std::vector<uint8_t> scalar; Ok(owner->GetForUpdate("held", &scalar));
    const std::array<axiom::Slice, 2> keys{"held", "other"};
    std::array<std::vector<uint8_t>, 2> values; std::array<axiom::Status, 2> statuses;
    auto pending = std::async(std::launch::async, [&] {
        return waiter->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data());
    });
    WaitForLockWaiter(*db);
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    Ok(db->Put(no_wait, "independent", "progress while another key waits"));
    Ok(owner->Put("held", "after")); Ok(owner->Commit()); Ok(pending.get());
    Require(statuses[0].ok() && std::string(values[0].begin(), values[0].end()) == "before" &&
            statuses[1].IsNotFound(), "lock wait changed the transaction snapshot");
    Require(waiter->Commit().IsBusy(), "waiter accepted a version changed after its snapshot");
    Ok(waiter->Rollback());

    // A batch participating in a cycle must release the victim's existing ownership.
    auto a = Pessimistic(*db, 5000); auto b = Pessimistic(*db, 5000);
    Require(a->GetForUpdate("a", &scalar).IsNotFound() && b->GetForUpdate("b", &scalar).IsNotFound(),
            "deadlock fixture keys unexpectedly exist");
    const std::array<axiom::Slice, 2> a_keys{"b", "free-a"}, b_keys{"a", "free-b"};
    auto cycle = std::async(std::launch::async, [&] {
        return a->MultiGetForUpdate(a_keys.data(), a_keys.size(), values.data(), statuses.data());
    });
    WaitForLockWaiter(*db);
    std::array<std::vector<uint8_t>, 2> victim_values; std::array<axiom::Status, 2> victim_statuses;
    const auto victim = b->MultiGetForUpdate(b_keys.data(), b_keys.size(), victim_values.data(), victim_statuses.data());
    Require(victim.code() == axiom::Status::Code::kAborted, "batch cycle did not abort its victim");
    Ok(cycle.get()); Require(b->Commit().code() == axiom::Status::Code::kAborted, "deadlock victim stayed active");
    Ok(a->Rollback()); Ok(b->Rollback());

    owner = Pessimistic(*db); waiter = Pessimistic(*db, 5000); Ok(owner->GetForUpdate("held", &scalar));
    pending = std::async(std::launch::async, [&] {
        return waiter->MultiGetForUpdate(keys.data(), keys.size(), values.data(), statuses.data());
    });
    WaitForLockWaiter(*db); Ok(db->Close());
    const auto closed = pending.get();
    Require(closed.code() == axiom::Status::Code::kShutdownInProgress, "Close did not wake batch lock waiter");
    for (size_t i = 0; i < keys.size(); ++i)
        Require(values[i].empty() && statuses[i].code() == closed.code(), "closed lock batch retained stale output");
    Ok(owner->Rollback()); Ok(waiter->Rollback());
}
void Ttl(const std::string& path) {
    auto clock = std::make_shared<Clock>(); auto options = Options();
    options.clock = clock; options.ttl_seconds["default"] = 10;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    Ok(db->Put({}, "expired", "visible-at-start")); Ok(db->Put({}, "merge", "base")); Ok(db->Flush());
    clock->now.store(105000000); auto old = Begin(*db);
    Ok(old->Put("private", "")); Ok(old->Merge("merge", "-own"));
    clock->now.store(200000000);
    Check(*old, {"expired", "merge", "private"}, {{"expired", "visible-at-start"}, {"merge", "base-own"}, {"private", ""}}, true);
    auto latest = Begin(*db); Check(*latest, {"expired", "merge", "private"}, {}); Ok(latest->Rollback());
    Ok(old->Commit());
    auto committed = Begin(*db); Check(*committed, {"expired", "merge", "private"}, {{"merge", "-own"}, {"private", ""}});
    Ok(committed->Rollback()); Ok(db->Close());
}
}
int main(int argc, char** argv) {
    axiom::test::ParseFeatureWalMode(argc, argv);
    const auto root = std::filesystem::temp_directory_path() / ("axiom-transaction-multiget-" + std::to_string(getpid()));
    try {
        SnapshotsAndOverlay((root / "snapshots").string());
        FamiliesAndErrors((root / "families").string());
        Serializable((root / "serializable").string());
        UpdateValidation((root / "update-validation").string());
        PessimisticOwnership((root / "pessimistic").string());
        PessimisticWaits((root / "waits").string());
        Ttl((root / "ttl").string());
        std::filesystem::remove_all(root);
        std::cout << "PASS transaction batch reads/updates: snapshots, overlays, families, TTL, conflicts, locks, waits and Close\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
