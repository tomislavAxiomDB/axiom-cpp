#include "database.h"
#include "axiom/write_batch.h"
#include "axiom/db.h"
#include "compaction_filter_registry.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>
#include <unistd.h>

namespace {
// Test-only, per-thread allocation refusal after both snapshot calls have
// joined. Other callers and all representative binaries use their allocator.
thread_local std::atomic<bool>* refuse_snapshot_allocation = nullptr;
}
void* operator new(std::size_t bytes) {
    if (refuse_snapshot_allocation && refuse_snapshot_allocation->exchange(false))
        throw std::bad_alloc();
    if (void* result = std::malloc(bytes ? bytes : 1)) return result;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace axiom {
struct DatabaseBatchTestPeer {
    static Status OwnedWrite(Database& db, const WriteBatch& batch) {
#ifdef AXIOM_TEST_OWNED_PUBLICATION_BASELINE
        return db.Write(batch);
#else
        return db.WriteKeyOwned({}, batch);
#endif
    }
    static Status OwnedWrite(Database& db, const WriteOptions& options, const WriteBatch& batch) {
        return db.WriteKeyOwned(options, batch);
    }
    static auto Epoch(Database& db) { return db.range_write_epoch_.Begin(); }
    static auto SnapshotFence(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.BeginSnapshotBoundary(db.next_sequence_number_, lease);
    }
    static auto SnapshotPublication(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.BeginPublication(db.next_sequence_number_, lease, 1);
    }
    static void CutHook(Database& db, std::function<void(uint64_t)> hook) {
#ifndef AXIOM_TEST_SNAPSHOT_CUT_BASELINE
        db.snapshot_cut_test_hook_ = std::move(hook);
#endif
    }
    static auto DelayedPoint(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.Reserve(db.next_sequence_number_, lease);
    }
    static MemtableSet* Active(Database& db) {
        return db.active_memtable_set_.load(std::memory_order_acquire);
    }
    static bool InstallDelayedPoint(Database& db, uint64_t sequence) {
        auto lock = db.LockActiveSetForWrite(false);
        auto* set = Active(db);
        const std::string key = "rotation-key", value = "before";
        const auto* bytes = reinterpret_cast<const uint8_t*>(key.data());
        auto* table = MemtableSet::KeyShardEnabled()
            ? set->SelectMemtableForKey(MemSpanHash{}({bytes, static_cast<uint32_t>(key.size())}), 0)
            : set->SelectMemtable(0);
        return table && table->Put(bytes, key.size(), reinterpret_cast<const uint8_t*>(value.data()),
                                  value.size(), sequence) == Memtable::PutResult::kInserted;
    }
    static bool CanFlushSnapshot(Database& db, const Snapshot& snapshot) {
        auto lock = db.LockActiveSetForWrite(false);
        try {
            for (auto* table : Active(db)->GetMemtables())
                (void)table->SnapshotSortedWithHistory(VersionRetention({snapshot.read_before()}));
            return true;
        } catch (const std::logic_error&) { return false; }
    }
    static auto HoldActive(Database& db) { return db.LockActiveSetForWrite(false); }
    static uint64_t GcBefore(Database& db) { return db.TombstoneGcBefore({}); }
    static uint64_t CloseGeneration(Database& db) {
        uint64_t before = 0;
        db.ForceFlushImpl(true, &before);
        return before;
    }
    static uint64_t SealedBefore(Database& db) { return db.sealed_l0_before_.load(); }
    static void ClosePredecessor(Database& db, uint64_t before) {
        db.MaybeCloseSealedL0Generation(before - 1);
    }
    static bool ClosedCohortsComplete(Database& db, uint64_t before) {
        std::map<uint64_t, uint32_t> spans;
        for (const auto& run : db.bucket_id_allocator_->GetCompleteRunsInTier(0))
            if (run.generation_seq && *run.generation_seq < before)
                spans[*run.generation_seq] += run.generation_span;
        for (const auto& entry : spans) if (entry.second != db.config_.k_l0) return false;
        return true;
    }
    static void ExhaustSoon(Database& db) { db.next_sequence_number_.store(kMaxRecordSequence - 2); }
    static void Hook(Database& db, std::function<void(uint64_t)> hook) {
        db.point_batch_publication_test_hook_ = std::move(hook);
    }
    static void PreparedHook(Database& db, std::function<void()> hook) {
        db.batch_prepared_test_hook_ = std::move(hook);
    }
    static bool SnapshotWaiting(Database& db) {
        return (db.next_sequence_number_.load() >> 63) != 0 ||
               db.batch_exclusive_waiters_.load() != 0;
    }
    static bool WithinBudget(Database& db) {
        const auto b = db.memtable_budget_->GetSnapshot();
        return b.reserved_bytes + b.cache_reserved_bytes <= b.memtable_limit_bytes &&
               b.peak_reserved_bytes <= b.memtable_limit_bytes;
    }
    static long SnapshotGroupOwners(Database& db) {
#ifdef AXIOM_TEST_SNAPSHOT_GROUP_BASELINE
        return 0;
#else
        std::lock_guard<std::mutex> lock(db.snapshot_group_mutex_);
        return db.snapshot_group_.use_count();
#endif
    }
    static auto HoldSnapshotDelivery(Database& db) {
        std::shared_ptr<Database::SnapshotGroup> group;
        {
            std::lock_guard<std::mutex> membership(db.snapshot_group_mutex_);
            group = db.snapshot_group_;
        }
        if (!group) throw std::logic_error("no pending snapshot delivery");
        std::unique_lock<std::mutex> delivery(group->mutex);
        return std::make_pair(std::move(group), std::move(delivery));
    }
    static size_t Snapshots(Database& db) { return db.snapshots_.LiveCount(); }
};
struct TransactionTestPeer {
    static void Hook(DB& db, std::function<void(uint64_t)> hook) {
        db.SetPointBatchPublicationTestHook(std::move(hook));
    }
};
}
namespace {
using namespace std::chrono_literals;
void Require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
std::string Read(axiom::Database& db, const char* key, const axiom::Snapshot& snapshot = {}) {
    std::vector<uint8_t> bytes;
    const auto status = db.Get(axiom::ReadOptions{snapshot}, key, &bytes);
    if (status.IsNotFound()) return "<missing>";
    Ok(status); return {bytes.begin(), bytes.end()};
}
axiom::DatabaseConfig Config(const std::string& path) {
    // Existing two-shard batch correctness fixture, never a benchmark profile.
    axiom::DatabaseConfig c;
    c.data_directory = path; c.disable_wal = true;
    c.size_tiered = true; c.rolling_bottom = true;
    c.num_memtables = 2; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64; c.max_immutable_memtable_sets = 2;
    c.delayed_write_bytes_per_sec = 0; c.num_flush_threads = 1;
    c.num_flush_sort_threads = 2; c.num_compaction_threads = 1;
    c.merge_partitions = 2; c.k_l0 = 4; c.k_general = 4;
    c.l0_max_generations = 4; c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8; c.malloc_trim_interval_ms = 0;
    return c;
}
void ManualGenerationClosure(const std::string& path, bool absent, bool wal) {
    using Peer = axiom::DatabaseBatchTestPeer;
    auto config = Config(path); config.disable_wal = !wal;
    {
        axiom::Database db(config);
        axiom::WriteBatch seed; Ok(seed.Put("keep", "value")); Ok(db.Write(seed));
        db.ForceFlush();
        if (absent) {
            axiom::WriteBatch range; Ok(range.DeleteRange("z", "zz")); Ok(db.Write(range));
            db.ForceFlush();
            Require(Peer::Active(db) == nullptr, "range fixture retained an active successor");
        } else {
            Require(Peer::Active(db) && Peer::Active(db)->L0GenerationSlot() != 0,
                    "empty fixture did not retain a partial generation");
        }
        const uint64_t before = Peer::CloseGeneration(db);
        Require(before > 0 && Peer::SealedBefore(db) >= before &&
                Peer::ClosedCohortsComplete(db, before),
                "manual flush left a closed generation waiting for absent slots");
        // Closing completed predecessors must not depend on a writer that
        // owns admission while waiting for the flush pipeline to free memory.
        auto admission = Peer::HoldActive(db);
        auto close = std::async(std::launch::async, [&] { Peer::ClosePredecessor(db, before); });
        const bool independent = close.wait_for(250ms) == std::future_status::ready;
        admission.unlock(); close.get();
        Require(independent, "generation closure waited for writer admission ownership");
        Ok(db.CompactRange());
        Require(Read(db, "keep") == "value" && Peer::WithinBudget(db),
                "generation closure lost data or exceeded the existing memory budget");
    }
    axiom::Database reopened(config);
    Require(Read(reopened, "keep") == "value", "closed generation did not survive reopen");
}
bool GroupJoined(axiom::Database& db, long owners) {
#ifdef AXIOM_TEST_SNAPSHOT_GROUP_BASELINE
    return true;
#else
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (axiom::DatabaseBatchTestPeer::SnapshotGroupOwners(db) >= owners) return true;
        std::this_thread::yield();
    }
    return false;
#endif
}
void SharedSnapshotRegistration(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed;
    Ok(seed.Put("group-key", "before")); Ok(seed.Put("group-delete", "before"));
    Ok(db.Write(seed));
    { const auto initial = db.GetSnapshot(); }
    axiom::WriteSequenceDomain::Lease lease;
    auto fence = Peer::SnapshotPublication(db, lease);
    std::promise<void> first_entered, second_entered;
    auto first = std::async(std::launch::async, [&] {
        first_entered.set_value(); return db.GetSnapshot();
    });
    first_entered.get_future().wait();
    const bool leader = GroupJoined(db, 2);
    auto second = std::async(std::launch::async, [&] {
        second_entered.set_value(); return db.GetSnapshot();
    });
    second_entered.get_future().wait();
    const bool joined = GroupJoined(db, 3);
    fence.Publish();
    auto a = first.get(), b = second.get();
    Require(leader && joined, "overlapping snapshot did not join the active boundary");
    Require(a.read_before() == b.read_before() && Peer::Snapshots(db) == 1,
            "overlapping snapshots retained separate registrations");
    axiom::WriteBatch update;
    Ok(update.Put("group-key", "intermediate")); Ok(update.Put("group-key", "after"));
    Ok(update.Delete("group-delete")); Ok(Peer::OwnedWrite(db, update));
    auto fresh = db.GetSnapshot();
    Require(fresh.read_before() > a.read_before() && Peer::Snapshots(db) == 2 &&
            Read(db, "group-key", fresh) == "after" &&
            Read(db, "group-delete", fresh) == "<missing>",
            "later snapshot reused a completed group or lost batch ordinal/delete");
    db.ForceFlush();
    a = {};
    Require(Peer::Snapshots(db) == 2 && Read(db, "group-key", b) == "before" &&
            Read(db, "group-delete", b) == "before",
            "shared registration released history before the final copy");
    b = {}; fresh = {};
    Require(Peer::Snapshots(db) == 0 && Peer::WithinBudget(db),
            "completed snapshot group retained registration or exceeded pipeline budget");
}
void SnapshotDeliveryProgress(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed, update;
    Ok(seed.Put("delivery-key", "before")); Ok(seed.Put("delivery-delete", "before"));
    Ok(db.Write(seed));
    { const auto initial = db.GetSnapshot(); }
    axiom::WriteSequenceDomain::Lease lease;
    auto fence = Peer::SnapshotPublication(db, lease);
    auto first = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool leader = GroupJoined(db, 2);
    auto second = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool joined = GroupJoined(db, 3);
    auto delivery = Peer::HoldSnapshotDelivery(db);
    fence.Publish();
    const auto until = std::chrono::steady_clock::now() + 5s;
    bool registered = false;
    while (std::chrono::steady_clock::now() < until) {
        if (Peer::Snapshots(db) == 1 && Peer::SnapshotGroupOwners(db) == 0) {
            registered = true; break;
        }
        std::this_thread::yield();
    }
    Ok(update.Put("delivery-key", "after")); Ok(update.Delete("delivery-delete"));
    auto writer = std::async(std::launch::async, [&] { return Peer::OwnedWrite(db, update); });
    const bool independent = writer.wait_for(250ms) == std::future_status::ready;
    const bool undelivered = first.wait_for(0ms) != std::future_status::ready &&
                             second.wait_for(0ms) != std::future_status::ready;
    axiom::Snapshot later;
    bool fresh = false;
    if (registered && independent) {
        later = db.GetSnapshot();
        fresh = Read(db, "delivery-key", later) == "after" &&
                Read(db, "delivery-delete", later) == "<missing>";
        // The undelivered handle is already registered with retention.
        db.ForceFlush();
    }
    // Always unblock and join before reporting a dependency failure.
    delivery.second.unlock();
    Ok(writer.get());
    auto a = first.get(), b = second.get();
    delivery.first.reset();
    Require(leader && joined && registered && independent && undelivered,
            "independent publication waited for snapshot delivery");
    Require(fresh && a.read_before() == b.read_before() &&
            later.read_before() > a.read_before() &&
            Read(db, "delivery-key", a) == "before" &&
            Read(db, "delivery-delete", b) == "before",
            "delayed snapshot delivery lost its cut, retention or later freshness");
    a = {}; b = {}; later = {};
    Require(Peer::Snapshots(db) == 0 && Peer::WithinBudget(db),
            "delayed snapshot delivery retained a handle or exceeded its budget");
}
void IndependentSnapshotReaders(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed, update;
    Ok(seed.Put("reader-key", "before")); Ok(seed.Put("reader-delete", "before"));
    Ok(db.Write(seed));
    { const auto initial = db.GetSnapshot(); }
    std::promise<void> captured, release;
    auto released = release.get_future().share();
    std::atomic<unsigned> cuts{0};
    Peer::CutHook(db, [&](uint64_t) {
        if (cuts.fetch_add(1) == 0) { captured.set_value(); released.wait(); }
    });
    auto first = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool held = captured.get_future().wait_for(5s) == std::future_status::ready;
    Ok(update.Put("reader-key", "after")); Ok(update.Delete("reader-delete"));
    const auto written = Peer::OwnedWrite(db, update);
    auto second = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool independent = second.wait_for(250ms) == std::future_status::ready;
    release.set_value();
    auto a = first.get(), b = second.get();
    Peer::CutHook(db, {});
    Ok(written);
    Require(held && independent && a.read_before() < b.read_before(),
            "later snapshot waited for an earlier reader with no unpublished writes");
    const auto correct = [&] {
        return Read(db, "reader-key", a) == "before" &&
               Read(db, "reader-delete", a) == "before" &&
               Read(db, "reader-key", b) == "after" &&
               Read(db, "reader-delete", b) == "<missing>";
    };
    Require(correct(), "independent snapshot readers lost old or current bytes");
    db.ForceFlush();
    Require(correct(), "independent snapshot readers lost history after flush");
    a = {}; b = {};
    Require(Peer::Snapshots(db) == 0 && Peer::WithinBudget(db),
            "independent snapshot readers leaked retention or exceeded pipeline budget");
}

void SnapshotGroupFailure(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteSequenceDomain::Lease lease;
    auto fence = Peer::SnapshotPublication(db, lease);
    std::atomic<bool> refuse{false};
    auto first = std::async(std::launch::async, [&] {
        refuse_snapshot_allocation = &refuse;
        try { const auto snapshot = db.GetSnapshot(); }
        catch (const std::bad_alloc&) { refuse_snapshot_allocation = nullptr; return true; }
        refuse_snapshot_allocation = nullptr; return false;
    });
    const bool leader = GroupJoined(db, 2);
    auto second = std::async(std::launch::async, [&] {
        try { const auto snapshot = db.GetSnapshot(); }
        catch (const std::bad_alloc&) { return true; }
        return false;
    });
    const bool joined = GroupJoined(db, 3);
    refuse.store(true);
    fence.Publish();
    const bool failed_first = first.get(), failed_second = second.get();
    Require(leader && joined && failed_first && failed_second && !refuse.load() &&
            Peer::Snapshots(db) == 0 && Peer::SnapshotGroupOwners(db) == 0,
            "failed snapshot leader stranded members or retained a partial registration");
    auto retry = db.GetSnapshot();
    Require(bool(retry) && Peer::Snapshots(db) == 1,
            "failed snapshot group prevented a new boundary");
}
void SnapshotGroupTime(const std::string& path) {
    class TestClock final : public axiom::Clock {
    public:
        std::atomic<uint64_t> now{100000000};
        uint64_t NowMicros() const noexcept override { return now.load(); }
    };
    using Peer = axiom::DatabaseBatchTestPeer;
    auto clock = std::make_shared<TestClock>();
    auto config = Config(path);
    config.compaction_filters = std::make_shared<axiom::CompactionFilterRegistry>(
        axiom::CompactionFilterRegistry::Requested{}, false, clock);
    config.compaction_filters->Install(0, nullptr, 10);
    axiom::Database db(config);
    axiom::WriteSequenceDomain::Lease lease;
    auto fence = Peer::SnapshotPublication(db, lease);
    auto first = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool leader = GroupJoined(db, 2);
    auto second = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool joined = GroupJoined(db, 3);
    clock->now.store(200000000);
    fence.Publish();
    const auto a = first.get(), b = second.get();
    Require(leader && joined && a.read_time_micros() == 200000000 &&
            b.read_time_micros() == a.read_time_micros() && Peer::Snapshots(db) == 1,
            "shared TTL instant preceded a member or was sampled separately");
    clock->now.store(300000000);
    const auto later = db.GetSnapshot();
    Require(later.read_time_micros() == 300000000 && Peer::Snapshots(db) == 2,
            "later TTL snapshot reused a completed group timestamp");
}
void TombstoneGcProgress(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    Ok(db.Put({}, "gc-anchor", "before"));
    uint64_t oldest = UINT64_MAX;
    for (const auto* table : Peer::Active(db)->GetMemtables())
        if (auto range = table->GetSequenceRange()) oldest = std::min(oldest, range->first);
    auto admission = Peer::HoldActive(db);
    std::promise<void> entered;
    auto started = entered.get_future();
    auto collector = std::async(std::launch::async, [&] { entered.set_value(); return Peer::GcBefore(db); });
    started.wait();
    const bool independent = collector.wait_for(250ms) == std::future_status::ready;
    // A writer can hold this lock while waiting for memory that only flush
    // and compaction can free. Never retain the test lock after the assertion.
    admission.unlock();
    const uint64_t before = collector.get();
    Require(independent, "tombstone collection waited for writer admission ownership");
    Require(before == oldest, "nonblocking tombstone census lost the active table's oldest record");
    db.ForceFlush();
    Require(Peer::GcBefore(db) == oldest && Read(db, "gc-anchor") == "before" && Peer::WithinBudget(db),
            "tombstone census lost coverage across flush or exceeded memory budget");
}

void SnapshotAcrossRotation(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    Ok(db.Put({}, "rotation-anchor", "seed"));
    { const auto initial = db.GetSnapshot(); }
    auto* original = Peer::Active(db);
    axiom::WriteSequenceDomain::Lease lease;
    auto earlier = Peer::DelayedPoint(db, lease);
    std::promise<uint64_t> entered;
    std::promise<void> release;
    auto reached = entered.get_future();
    auto released = release.get_future().share();
    Peer::CutHook(db, [&](uint64_t boundary) { entered.set_value(boundary); released.wait(); });
    auto reader = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool captured = reached.wait_for(5s) == std::future_status::ready;
    uint64_t first_cut = captured ? reached.get() : 0;
    std::future<void> flushing;
    bool rotated = false, installed = false;
    axiom::Status marker, update;
    if (captured) {
        flushing = std::async(std::launch::async, [&] { db.ForceFlush(); });
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (Peer::Active(db) == original && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
        rotated = Peer::Active(db) != original;
        if (rotated) {
            marker = db.Put({}, "rotation-marker", "new owner");
            if (marker.ok()) installed = Peer::InstallDelayedPoint(db, earlier.first());
            if (installed) update = db.Put({}, "rotation-key", "after");
        }
    }
    // The ordinary point path reserves its sequence before selecting a set.
    // The peer performs that same delayed installation without a production
    // hot-path hook. Release every test-owned dependency before any assertion.
    earlier.Complete(); release.set_value();
    auto snapshot = reader.get(); Peer::CutHook(db, {});
    if (flushing.valid()) flushing.get();
    const bool flushable = rotated && installed && Peer::CanFlushSnapshot(db, snapshot);
    const bool retried = snapshot.read_before() > first_cut;
    const auto visible = Read(db, "rotation-key", snapshot);
    snapshot = {};
    Require(captured && rotated && installed && marker.ok() && update.ok(), "rotation fixture did not reach the delayed writer schedule");
    Require(flushable, "snapshot kept a cut whose successor has no protected history");
    Require(retried && visible == "after", "rotated snapshot did not acquire a fresh complete cut");
    db.ForceFlush();
    Require(Read(db, "rotation-key") == "after" && Peer::WithinBudget(db), "rotation retry lost data or exceeded memory budget");
}

void IndependentPublication(const std::string& path, bool rollback) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed, first, second;
    Ok(seed.Put("owned-a", "before")); Ok(seed.Put("owned-delete", "before"));
    Ok(seed.Put("owned-b", "before"));
    Ok(first.Put("owned-a", "intermediate")); Ok(first.Put("owned-a", "after"));
    Ok(first.Delete("owned-delete"));
    Ok(second.Put("owned-b", "after")); Ok(second.Put("owned-other", "after"));
    std::promise<axiom::Status> seeded;
    std::promise<void> start, entered, release;
    auto start_first = start.get_future().share();
    auto release_first = release.get_future().share();
    auto reached = entered.get_future();
    // Keep the seed writer alive so the two participants own distinct actual
    // sticky writer shards rather than relying on thread registration order.
    auto a = std::async(std::launch::async, [&] {
        seeded.set_value(db.Write(seed));
        start_first.wait();
        return Peer::OwnedWrite(db, first);
    });
    const auto seed_status = seeded.get_future().get();
    const auto old = db.GetSnapshot();
    Peer::Hook(db, [&](uint64_t records) {
        if (records != first.Count()) return;
        entered.set_value(); release_first.wait();
        if (rollback) throw std::bad_alloc();
    });
    start.set_value();
    const bool reserved = reached.wait_for(5s) == std::future_status::ready;
    auto b = std::async(std::launch::async, [&] { return Peer::OwnedWrite(db, second); });
    const bool independent = b.wait_for(250ms) == std::future_status::ready;
    const bool private_image = Read(db, "owned-a") == "before" &&
                              Read(db, "owned-delete") == "before";
    const bool second_visible = !independent || Read(db, "owned-b") == "after";
    auto snapshotting = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool snapshot_waited = snapshotting.wait_for(50ms) != std::future_status::ready;
    release.set_value(); // Always release test-owned dependencies before joins.
    const auto first_status = a.get(); Ok(b.get()); Ok(seed_status);
    const auto current = snapshotting.get(); Peer::Hook(db, {});
    Require(reserved && private_image && second_visible && snapshot_waited,
            "owned publication exposed private records or an incomplete snapshot cut");
    Require(independent, "independent key-owned publication waited for unrelated owner");
    if (rollback) Require(first_status.IsBusy(), "owned allocation failure did not roll back");
    else Ok(first_status);
    Require(Read(db, "owned-a", current) == (rollback ? "before" : "after") &&
            Read(db, "owned-delete", current) == (rollback ? "before" : "<missing>") &&
            Read(db, "owned-b", current) == "after",
            "owned snapshot lost a same-key ordinal, deletion or completed independent image");
    db.ForceFlush();
    Require(Read(db, "owned-a", old) == "before" &&
            Read(db, "owned-delete", old) == "before" &&
            Read(db, "owned-b", old) == "before",
            "owned publication lost protected history after flush");
    Require(Peer::WithinBudget(db), "owned publication exceeded pipeline memory");
}

void PreparedSnapshotProgress(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed, first, second;
    Ok(seed.Put("cut-a", "before")); Ok(seed.Put("cut-delete", "before"));
    Ok(seed.Put("cut-b", "before"));
    Ok(first.Put("cut-a", "intermediate")); Ok(first.Put("cut-a", "after"));
    Ok(first.Delete("cut-delete"));
    Ok(second.Put("cut-b", "after")); Ok(second.Put("cut-other", "after"));
    std::promise<axiom::Status> seeded;
    std::promise<void> start, entered, release, second_prepared;
    std::promise<uint64_t> first_cut, later_cut;
    auto start_first = start.get_future().share();
    auto release_first = release.get_future().share();
    auto reached = entered.get_future();
    auto prepared = second_prepared.get_future();
    auto cut = first_cut.get_future(); auto next_cut = later_cut.get_future();
    std::atomic<size_t> preparations{0}, cuts{0};
    auto a = std::async(std::launch::async, [&] {
        seeded.set_value(db.Write(seed)); start_first.wait();
        return Peer::OwnedWrite(db, first);
    });
    const auto seed_status = seeded.get_future().get();
    const auto old = db.GetSnapshot();
    Peer::PreparedHook(db, [&] {
        if (preparations.fetch_add(1) == 1) second_prepared.set_value();
    });
    Peer::Hook(db, [&](uint64_t count) {
        if (count == first.Count()) { entered.set_value(); release_first.wait(); }
    });
    Peer::CutHook(db, [&](uint64_t bound) {
        const auto n = cuts.fetch_add(1);
        if (n == 0) first_cut.set_value(bound);
        if (n == 1) later_cut.set_value(bound);
    });
    start.set_value();
    const bool held = reached.wait_for(5s) == std::future_status::ready;
    auto snapshotting = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
#ifdef AXIOM_TEST_SNAPSHOT_CUT_BASELINE
    const auto until = std::chrono::steady_clock::now() + 5s;
    while (!Peer::SnapshotWaiting(db) && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    const bool captured = Peer::SnapshotWaiting(db);
#else
    const bool captured = cut.wait_for(5s) == std::future_status::ready;
#endif
    const bool complete_cut_waited = snapshotting.wait_for(50ms) != std::future_status::ready;
    auto b = std::async(std::launch::async, [&] { return Peer::OwnedWrite(db, second); });
    const bool independent_preparation = prepared.wait_for(250ms) == std::future_status::ready;
    const bool independent_publication = b.wait_for(250ms) == std::future_status::ready;
    std::future<axiom::Snapshot> later_snapshot;
    bool closed_membership = false;
    uint64_t initial_bound = 0, later_bound = 0;
    if (independent_publication) {
        later_snapshot = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
        closed_membership = next_cut.wait_for(250ms) == std::future_status::ready;
        if (closed_membership) { initial_bound = cut.get(); later_bound = next_cut.get(); }
    }
    release.set_value(); // Release test-owned dependencies before every join/check.
    const auto a_status = a.get(); const auto current = snapshotting.get();
    const auto b_status = b.get();
    const auto fresh = later_snapshot.valid() ? later_snapshot.get() : axiom::Snapshot{};
    Peer::Hook(db, {}); Peer::PreparedHook(db, {}); Peer::CutHook(db, {});
    Ok(seed_status); Ok(a_status); Ok(b_status);
    Require(held && captured && complete_cut_waited,
            "prepared snapshot did not wait for the complete earlier image");
    Require(independent_preparation,
            "snapshot waiting for a prepared image closed independent preparation");
    Require(independent_publication,
            "independent publication waited for snapshot's earlier image");
    Require(closed_membership && later_bound > initial_bound &&
            current.read_before() == initial_bound && fresh.read_before() == later_bound,
            "caller after a later committed image joined an older pending snapshot cut");
    Require(Read(db, "cut-a", current) == "after" &&
            Read(db, "cut-delete", current) == "<missing>" &&
            Read(db, "cut-b", current) == "before" &&
            Read(db, "cut-other", current) == "<missing>" &&
            Read(db, "cut-b", fresh) == "after" &&
            Read(db, "cut-other", fresh) == "after" &&
            Read(db, "cut-b") == "after",
            "prepared snapshot crossed a later image or lost an earlier ordinal/delete");
    db.ForceFlush();
    Require(Read(db, "cut-a", old) == "before" &&
            Read(db, "cut-delete", old) == "before" &&
            Read(db, "cut-b", old) == "before" &&
            Read(db, "cut-a", current) == "after" &&
            Read(db, "cut-delete", current) == "<missing>" &&
            Read(db, "cut-b", current) == "before" &&
            Read(db, "cut-b", fresh) == "after" && Peer::WithinBudget(db),
            "non-fencing snapshot cut lost retained history or pipeline bounds after flush");
}

void ConcurrentLatestEpoch(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed; Ok(seed.Put("epoch", "stable")); Ok(db.Write(seed));
    const auto snapshot = db.GetSnapshot();
    auto first = Peer::Epoch(db); auto second = Peer::Epoch(db);
    auto latest = std::async(std::launch::async, [&] { return Read(db, "epoch"); });
    const bool waited_for_both = latest.wait_for(50ms) != std::future_status::ready;
    // Completion order is independent of start order. One completion must not
    // make a multi-writer epoch appear stable while another image is unfinished.
    first.Complete();
    const bool waited_for_last = latest.wait_for(50ms) != std::future_status::ready;
    const auto fixed = Read(db, "epoch", snapshot);
    second.Complete();
    Require(latest.get() == "stable" && fixed == "stable" &&
            waited_for_both && waited_for_last,
            "latest read accepted overlapping images or blocked a fixed snapshot");
}

void NoWaitAndExhaustion(const std::string& path) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(Config(path));
    axiom::WriteBatch seed; Ok(seed.Put("exhaust", "before")); Ok(db.Write(seed));
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    axiom::WriteBatch batch; Ok(batch.Put("exhaust", "after"));
    axiom::Status rejected;
    {
        axiom::WriteSequenceDomain::Lease lease;
        auto fence = Peer::SnapshotFence(db, lease);
        auto writer = std::async(std::launch::async, [&] {
            return Peer::OwnedWrite(db, no_wait, batch);
        });
        const bool immediate = writer.wait_for(250ms) == std::future_status::ready;
        fence.Release(); rejected = writer.get();
        Require(immediate && rejected.IsBusy(), "owned no_slowdown waited for a snapshot fence");
    }
    Require(Read(db, "exhaust") == "before", "refused owned write exposed bytes");
    Peer::ExhaustSoon(db); Ok(Peer::OwnedWrite(db, batch));
    axiom::WriteBatch overflow;
    Ok(overflow.Put("exhaust", "wrong")); Ok(overflow.Delete("other"));
    Ok(overflow.Put("third", "wrong"));
    Require(Peer::OwnedWrite(db, overflow).IsInvalidArgument() &&
            Read(db, "exhaust") == "after" && Read(db, "third") == "<missing>",
            "owned sequence exhaustion exposed a partial batch");
    Require(Peer::WithinBudget(db), "owned retry/exhaustion exceeded pipeline memory");
}

void FacadeOwnership(const std::string& path) {
    axiom::Options options;
    options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 2;
    options.compaction_threads = 2; options.k_l0 = 2;
    options.k_general = 2; options.routing_bits = 12;
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    axiom::WriteBatch seed; Ok(seed.Put("facade-a", "before"));
    Ok(seed.Put("facade-delete", "before")); Ok(seed.Put("facade-b", "before"));
    std::promise<axiom::Status> seeded;
    std::promise<void> start, entered, release;
    auto start_first = start.get_future().share();
    auto release_first = release.get_future().share();
    auto reached = entered.get_future();
    auto a = std::async(std::launch::async, [&] {
        seeded.set_value(db->Write({}, seed)); start_first.wait();
        std::unique_ptr<axiom::Transaction> txn;
        auto status = db->BeginTransaction({}, {}, &txn);
        if (status.ok()) status = txn->Put("facade-a", "after");
        if (status.ok()) status = txn->Delete("facade-delete");
        return status.ok() ? txn->Commit() : status;
    });
    const auto seed_status = seeded.get_future().get();
    auto old = db->GetSnapshot();
    axiom::TransactionTestPeer::Hook(*db, [&](uint64_t count) {
        if (count == 2) { entered.set_value(); release_first.wait(); }
    });
    start.set_value();
    const bool held = reached.wait_for(5s) == std::future_status::ready;
    axiom::WriteBatch second; Ok(second.Put("facade-b", "after"));
    auto b = std::async(std::launch::async, [&] { return db->Write({}, second); });
    const bool independent = b.wait_for(250ms) == std::future_status::ready;
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    const auto conflicting = db->Put(no_wait, "facade-a", "incorrect");
    release.set_value(); Ok(a.get()); Ok(b.get()); Ok(seed_status);
    axiom::TransactionTestPeer::Hook(*db, {});
    Require(held && independent && conflicting.IsBusy(),
            "facade publication blocked independent keys or bypassed exact-key ownership");
    const auto check = [&](const char* key, const char* expected, const axiom::Snapshot& snapshot = {}) {
        std::vector<uint8_t> bytes;
        const auto status = db->Get(axiom::ReadOptions{snapshot}, key, &bytes);
        return expected ? status.ok() && std::string(bytes.begin(), bytes.end()) == expected
                        : status.IsNotFound();
    };
    Require(check("facade-a", "after") && check("facade-delete", nullptr) &&
            check("facade-b", "after") && check("facade-a", "before", old) &&
            check("facade-delete", "before", old) && check("facade-b", "before", old),
            "facade publication lost latest bytes, deletion or protected history");
    old = {}; Ok(db->Flush()); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, path, &db));
    Require(check("facade-a", "after") && check("facade-delete", nullptr) &&
            check("facade-b", "after"), "owned facade writes did not survive clean reopen");
    Ok(db->Close());
}
}
int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-owned-publication-" + std::to_string(getpid()));
    try {
        std::filesystem::create_directory(root);
        if (argc == 2 && std::string(argv[1]) == "--manual-generation-closure-only") {
            for (bool absent : {false, true}) for (bool wal : {false, true})
                ManualGenerationClosure((root / (std::to_string(absent) + std::to_string(wal))).string(), absent, wal);
            std::cout << "PASS manual closure of empty/absent generations, writer independence and reopen\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--tombstone-gc-progress-only") {
            TombstoneGcProgress((root / "gc-progress").string());
            std::cout << "PASS tombstone collection progresses without writer admission ownership\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--snapshot-rotation-only") {
            SnapshotAcrossRotation((root / "rotation").string());
            std::cout << "PASS snapshot rotation revalidates the protected owner after earlier writes finish\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--snapshot-delivery-only") {
            SnapshotDeliveryProgress((root / "delivery").string());
            std::cout << "PASS registered snapshot delivery is independent of publication\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--snapshot-group-only") {
            SharedSnapshotRegistration((root / "group").string());
#ifndef AXIOM_TEST_SNAPSHOT_GROUP_BASELINE
            SnapshotGroupFailure((root / "group-failure").string());
            SnapshotGroupTime((root / "group-time").string());
#endif
            std::cout << "PASS shared snapshot cut, lifetime, timestamp and failure fanout\n";
            return 0;
        }
        if (argc == 2 && (std::string(argv[1]) == "--prepared-snapshot-only" ||
                          std::string(argv[1]) == "--snapshot-cut-only")) {
            PreparedSnapshotProgress((root / "prepared-cut").string());
            std::cout << "PASS prepared snapshot cut and independent preparation\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--independent-readers-only") {
            IndependentSnapshotReaders((root / "readers").string());
            std::cout << "PASS snapshot readers progress independently with retained history\n";
            return 0;
        }
        for (bool absent : {false, true}) for (bool wal : {false, true})
            ManualGenerationClosure((root / ("closure-" + std::to_string(absent) + std::to_string(wal))).string(), absent, wal);
        SnapshotAcrossRotation((root / "rotation").string());
        TombstoneGcProgress((root / "gc-progress").string());
        IndependentSnapshotReaders((root / "readers").string());
        IndependentPublication((root / "progress").string(), false);
        IndependentPublication((root / "rollback").string(), true);
        PreparedSnapshotProgress((root / "prepared-cut").string());
        SharedSnapshotRegistration((root / "group").string());
        SnapshotDeliveryProgress((root / "delivery").string());
        SnapshotGroupFailure((root / "group-failure").string());
        SnapshotGroupTime((root / "group-time").string());
        ConcurrentLatestEpoch((root / "epoch").string());
        NoWaitAndExhaustion((root / "no-wait").string());
        FacadeOwnership((root / "facade").string());
        std::cout << "PASS independent owned publication, complete snapshot, rollback and history\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << " evidence=" << root << '\n';
        return 1;
    }
}
