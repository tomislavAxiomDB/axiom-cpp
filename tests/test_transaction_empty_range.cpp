#include "axiom/db.h"
#include <atomic>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
struct TransactionTestPeer {
    static void Hook(DB& db, std::function<void()> hook) { db.SetTransactionValidationTestHook(std::move(hook)); }
};
}
namespace {
bool wal = true;
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
axiom::Options Options() {
    // Existing bounded transaction correctness fixture, not performance settings.
    axiom::Options options; options.disable_wal = !wal; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12; return options;
}
std::unique_ptr<axiom::Transaction> Begin(axiom::DB& db) {
    axiom::WriteOptions writes; writes.sync = wal;
    std::unique_ptr<axiom::Transaction> result; Ok(db.BeginTransaction(writes, {}, &result)); return result;
}
void Predicates(const std::string& path) {
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    const auto& family = db->DefaultColumnFamily();
    auto tx = Begin(*db);
    Ok(tx->RequireEmptyRange(family, "child/", "child0"));
    Ok(db->Put({}, "child/a", "committed after snapshot"));
    Check(tx->Commit().IsBusy(), "snapshot-old absence accepted a committed phantom"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->RequireEmptyRange(family, "child/", "child0"));
    Ok(tx->Delete("child/a")); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->RequireEmptyRange(family, "child/", "child0"));
    Ok(tx->Put("child/a", "private")); Check(tx->Commit().IsBusy(), "private insertion escaped the predicate"); Ok(tx->Rollback());

    // Only the exact final Put in the same family is an exemption. A parent
    // present in the database, a different private key, or a tombstone is not.
    Ok(db->Put({}, "parent", "present"));
    for (unsigned mode = 0; mode < 3; ++mode) {
        tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
        Ok(tx->Put("child/a", "private"));
        if (mode == 1) Ok(tx->Put("other-parent", "different"));
        if (mode == 2) { Ok(tx->Put("parent", "restored")); Ok(tx->Delete("parent")); }
        Check(tx->Commit().IsBusy(), "non-Put or different parent waived the predicate"); Ok(tx->Rollback());
    }
    tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
    Ok(tx->SetSavePoint()); Ok(tx->Put("parent", "restored")); Ok(tx->RollbackToSavePoint());
    Ok(tx->Put("child/a", "private"));
    Check(tx->Commit().IsBusy(), "rolled-back restoration waived the predicate"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->SetSavePoint());
    Ok(tx->RequireEmptyRange(family, "child/", "child0")); Ok(tx->RollbackToSavePoint());
    Ok(tx->Put("child/a", "no remaining predicate")); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
    Ok(tx->Put("parent", "restored")); Ok(tx->Commit());
    tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
    Ok(tx->Put("parent", "stale restoration")); Ok(db->Put({}, "parent", "concurrent"));
    Check(tx->Commit().IsBusy(), "restoration lost ordinary write conflict validation"); Ok(tx->Rollback());

    std::unique_ptr<axiom::ColumnFamilyHandle> other;
    Ok(db->CreateColumnFamily("other", {}, &other));
    tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
    Ok(tx->Put(*other, "parent", "wrong family"));
    Check(tx->Commit().IsBusy(), "other-family Put waived the predicate"); Ok(tx->Rollback());
    tx = Begin(*db); Ok(tx->RequireEmptyRangeUnlessPut(*other, "child/", "child0", "parent"));
    Ok(tx->Put(*other, "parent", "restored")); Ok(db->DropColumnFamily(*other));
    Check(tx->Commit().IsInvalidArgument(), "restoration bypassed dropped-family validation"); Ok(tx->Rollback());
    tx = Begin(*db);
    Check(tx->RequireEmptyRange(family, "z", "a").IsInvalidArgument(), "reversed range accepted");
    Check(tx->RequireEmptyRangeUnlessPut(family, "a", "z", axiom::Slice(nullptr, 1)).IsInvalidArgument(), "invalid restoration key accepted");
    Ok(tx->Commit());
    Ok(db->Flush()); Ok(db->Close());
}
void Ownership(const std::string& path, bool restored) {
    using namespace std::chrono_literals;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Options(), path, &db));
    auto tx = Begin(*db); const auto& family = db->DefaultColumnFamily();
    Ok(tx->RequireEmptyRangeUnlessPut(family, "child/", "child0", "parent"));
    if (restored) Ok(tx->Put("parent", "restored")); else Ok(tx->Delete("parent"));
    std::promise<void> entered, release; auto arrived = entered.get_future();
    auto released = release.get_future().share(); std::atomic<bool> once{true};
    axiom::TransactionTestPeer::Hook(*db, [&] {
        if (once.exchange(false)) { entered.set_value(); released.wait(); }
    });
    auto commit = std::async(std::launch::async, [&] { return tx->Commit(); });
    const bool held = arrived.wait_for(5s) == std::future_status::ready;
    if (!held) { release.set_value(); commit.get(); throw std::runtime_error("commit did not reach validation boundary"); }
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    const auto child = db->Put(no_wait, "child/a", "concurrent");
    const auto parent = db->Put(no_wait, "parent", "conflicting");
    auto independent = std::async(std::launch::async, [&] {
        auto next = Begin(*db); Ok(next->Put("child0", "upper boundary is outside"));
        Ok(next->Put("unrelated", "progress")); return next->Commit();
    });
    const bool progressed = independent.wait_for(5s) == std::future_status::ready;
    release.set_value(); const auto result = commit.get(); const auto other = independent.get();
    axiom::TransactionTestPeer::Hook(*db, {});
    Ok(result); Ok(other);
    Check(parent.IsBusy(), "restoration/deletion lost exact parent ownership");
    Check(restored ? child.ok() : child.IsBusy(), "child range ownership does not follow final restoration");
    Check(progressed, "held child range serialized independent commits");
    uint64_t locks = 1; Check(db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0,
        "completed predicate retained ownership");
    Ok(db->Close());
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--wal-off") wal = false;
        auto pattern = (std::filesystem::temp_directory_path() / "axiom-empty-range.XXXXXX").string();
        std::vector<char> name(pattern.begin(), pattern.end()); name.push_back(0);
        Check(mkdtemp(name.data()) != nullptr, "mkdtemp failed"); const std::string root(name.data());
        std::cerr << "empty-range fixture: " << root << '\n';
        Predicates(root + "/predicates"); Ownership(root + "/required", false); Ownership(root + "/restored", true);
        std::filesystem::remove_all(root); std::cout << "transaction empty range PASS\n"; return 0;
    } catch (const std::exception& error) { std::cerr << "transaction empty range FAIL: " << error.what() << '\n'; return 1; }
}
