#include "database.h"
#include "axiom/write_batch.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct DatabaseBatchTestPeer {
    static void Hook(Database& db, std::function<void()> hook) {
        db.batch_prepared_test_hook_ = std::move(hook);
    }
    static auto Reserve(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.Reserve(db.next_sequence_number_, lease);
    }
    static bool PublishLate(Database& db, uint64_t seq, const std::string& key) {
        std::lock_guard<std::shared_mutex> lock(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load();
        if (!set) return false;
        const auto* bytes = reinterpret_cast<const uint8_t*>(key.data());
        auto* table = MemtableSet::KeyShardEnabled()
            ? set->MemtableForHash(MemSpanHash{}({bytes, static_cast<uint32_t>(key.size())}))
            : set->GetMemtables().front();
        const uint8_t value = 1;
        return table->Put(bytes, key.size(), &value, 1, seq) == Memtable::PutResult::kInserted;
    }
    static bool WithinBudget(Database& db) {
        const auto budget = db.memtable_budget_->GetSnapshot();
        return budget.reserved_bytes + budget.cache_reserved_bytes <= budget.memtable_limit_bytes &&
            budget.peak_reserved_bytes <= budget.memtable_limit_bytes;
    }
    static auto ActiveGeneration(Database& db) {
        auto* set = db.active_memtable_set_.load();
        return std::make_tuple(set, set ? set->L0GenerationSeq() : UINT64_MAX,
                              set ? set->L0GenerationSlot() : UINT32_MAX);
    }
    static bool RequiresCapacityDrain(Database& db) {
        return db.batch_write_active_.load(std::memory_order_acquire);
    }
    static auto ExclusivePreparation(Database& db) { return db.LockBatchPreparation(); }
    static size_t ExclusiveWaiters(Database& db) { return db.batch_exclusive_waiters_.load(); }
    static size_t SharedWaiters(Database& db) { return db.batch_shared_waiters_.load(); }
    static void PublicationHook(Database& db, std::function<void(uint64_t)> hook) {
        db.point_batch_publication_test_hook_ = std::move(hook);
    }
    static void ExhaustSoon(Database& db) { db.next_sequence_number_.store(kMaxRecordSequence - 2); }
    static void Pressure(Database& db, size_t sets) { db.immutable_memtable_sets_.store(sets); }
    static bool ActiveSealed(Database& db) {
        // The paused batch holds its writer token until the test releases it.
        const auto* set = db.active_memtable_set_.load();
        return set && set->IsLocked();
    }
};
} // namespace axiom

namespace {
using namespace std::chrono_literals;
using Model = std::map<std::string, std::string>;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
const uint8_t* Bytes(const std::string& value) {
    return reinterpret_cast<const uint8_t*>(value.data());
}
void Put(axiom::Database& db, const std::string& key, const std::string& value) {
    const auto error = db.Put(Bytes(key), key.size(), Bytes(value), value.size());
    if (error) throw std::system_error(error);
}
bool ReadEquals(axiom::Database& db, const std::string& key, const std::string& expected) {
    std::vector<uint8_t> actual;
    std::error_code error;
    const bool found = db.Get(Bytes(key), key.size(), actual, error);
    return found && !error && std::string(actual.begin(), actual.end()) == expected;
}
void Verify(axiom::Database& db, const Model& model) {
    for (const auto& [key, value] : model)
        Require(ReadEquals(db, key, value), "point read differs from batch model");
    std::vector<axiom::Database::ScanRecord> rows;
    std::error_code error;
    Require(db.Scan(nullptr, 0, model.size() + 1, rows, error) && !error,
            "batch model scan failed");
    Model scanned;
    for (const auto& row : rows)
        Require(scanned.emplace(std::string(row.key.begin(), row.key.end()),
                std::string(row.value.begin(), row.value.end())).second, "duplicate scan key");
    Require(scanned == model, "scan differs from batch model");
}
axiom::DatabaseConfig Config(const std::string& path, const std::string& mode) {
    axiom::DatabaseConfig config;
    config.data_directory = path;
    config.disable_wal = true;
    config.size_tiered = true;
    config.rolling_bottom = true;
    config.num_memtables = 2;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.max_immutable_memtable_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = mode == "--fused" ? 1 : 2;
    config.num_compaction_threads = 1;
    config.merge_partitions = 2;
    config.k_l0 = 4;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.trlmap_bit_space_power = 12;
    config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0;
    config.coalesced_l0_flush = mode == "--coalesced";
    config.fused_l0_promotion = mode == "--fused";
    return config;
}
void ModelAndFailures(const axiom::DatabaseConfig& config) {
    Model model{{"", "empty-key"}, {"x", "old"}, {"y", "old"}};
    {
        axiom::Database db(config);
        for (const auto& [key, value] : model) Put(db, key, value);
        axiom::WriteBatch batch;
        Check(db.Write(batch));
        Check(batch.Put("x", "first"));
        Check(batch.Delete("x"));
        Check(batch.Put("x", "last"));
        Check(batch.Delete("y"));
        Check(batch.Put("", ""));
        Check(batch.Put(std::string(1025, 'k'), std::string(16385, 'v')));
        Check(db.Write(batch));
        model["x"] = "last";
        model.erase("y");
        model[""] = "";
        model[std::string(1025, 'k')] = std::string(16385, 'v');
        Verify(db, model);

        // Rejection after private insertion has begun must discard every
        // operation, including a prefix that would otherwise look valid.
        batch.Clear();
        Check(batch.Put("must-stay-absent", "bad"));
        for (size_t i = 0; i < 70000; ++i) Check(batch.Delete(""));
        Require(db.Write(batch).IsInvalidArgument(), "oversized batch was accepted");
        Verify(db, model);
        batch.Clear();
        Check(batch.Put("must-stay-absent", "bad"));
        Check(batch.Merge("a", "operand"));
        Require(db.Write(batch).IsNotSupported(), "unsupported merge batch was accepted");
        Verify(db, model);
        batch.Clear();
        Check(batch.Put("must-stay-absent", "bad", 7));
        Require(db.Write(batch).IsNotSupported(), "unsupported family batch was accepted");

        std::mt19937 random(4911);
        for (unsigned round = 0; round < 24; ++round) {
            batch.Clear();
            Model next = model;
            for (unsigned operation = 0; operation < 24; ++operation) {
                const auto id = random() % 40;
                const std::string key = id == 0 ? "" : "key-" + std::to_string(id);
                if (random() % 3 == 0) { Check(batch.Delete(key)); next.erase(key); }
                else {
                    const std::string value(random() % 100, static_cast<char>(round));
                    Check(batch.Put(key, value)); next[key] = value;
                }
            }
            Check(db.Write(batch));
            model = std::move(next);
            Put(db, "point", std::to_string(round));
            model["point"] = std::to_string(round);
            if (round % 4 == 3) db.ForceFlush();
            Verify(db, model);
            Require(axiom::DatabaseBatchTestPeer::WithinBudget(db), "batch exceeded pipeline budget");
        }
        db.ForceFlush();
        Verify(db, model);
    }
    {
        axiom::Database db(config);
        Verify(db, model);
        axiom::WriteBatch erase;
        for (const auto& [key, value] : model) { (void)value; Check(erase.Delete(key)); }
        Check(db.Write(erase));
        db.ForceFlush();
        Verify(db, {});
    }
    {
        axiom::Database db(config);
        Verify(db, {});
        axiom::WriteBatch reuse;
        Check(reuse.Put("", ""));
        Check(reuse.Put("reused", ""));
        Check(db.Write(reuse));
    }
    {
        axiom::Database db(config);
        Verify(db, {{"", ""}, {"reused", ""}});
    }
}

void WalAtomicBatch(axiom::DatabaseConfig config) {
    config.disable_wal = false;
    {
    axiom::Database db(config);
    axiom::WriteBatch batch;
    Check(batch.Put("a", "one"));
    Check(batch.Put("b", "two"));
    axiom::WriteOptions writes;
    writes.sync = true;
    Check(db.Write(writes, batch));
    Verify(db, {{"a", "one"}, {"b", "two"}});
    Put(db, "ordinary", "still works");
    db.ForceFlush();
    Verify(db, {{"a", "one"}, {"b", "two"}, {"ordinary", "still works"}});
    }
    axiom::Database reopened(config);
    Verify(reopened, {{"a", "one"}, {"b", "two"}, {"ordinary", "still works"}});
}

void SharedGeneration(const axiom::DatabaseConfig& config) {
    axiom::Database db(config);
    Put(db, "left", "before");
    Put(db, "right", "before");
    const auto generation = axiom::DatabaseBatchTestPeer::ActiveGeneration(db);
    const auto snapshot = db.GetSnapshot();
    axiom::DatabaseBatchTestPeer::Hook(db, [&] {
        Require(!axiom::DatabaseBatchTestPeer::RequiresCapacityDrain(db),
                "a fitting point batch forced the background flush boundary");
    });
    for (unsigned i = 0; i < 128; ++i) {
        axiom::WriteBatch batch;
        Check(batch.Put("left", std::to_string(i)));
        Check(batch.Delete("right"));
        Check(batch.Put("right", std::to_string(i)));
        Check(db.Write(batch));
        Require(axiom::DatabaseBatchTestPeer::ActiveGeneration(db) == generation,
                "a small transaction replaced its active memtable generation");
        uint64_t immutable = UINT64_MAX;
        Require(db.GetIntProperty("axiom.immutable-memtable-sets", &immutable) && immutable == 0,
                "a small transaction queued a memtable flush");
        Require(axiom::DatabaseBatchTestPeer::WithinBudget(db), "shared batch escaped the pipeline budget");
    }
    axiom::DatabaseBatchTestPeer::Hook(db, {});
    axiom::ReadOptions read;
    read.snapshot = snapshot;
    for (const char* key : {"left", "right"}) {
        std::vector<uint8_t> value;
        Check(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == "before", "shared batch lost snapshot history");
    }
    Verify(db, {{"left", "127"}, {"right", "127"}});
    db.ForceFlush();
    for (const char* key : {"left", "right"}) {
        std::vector<uint8_t> value;
        Check(db.Get(read, key, &value));
        Require(std::string(value.begin(), value.end()) == "before", "shared-generation flush lost history");
    }
}

void CapacityAndRollback(const axiom::DatabaseConfig& config) {
    Model model{{"seed", "preserved"}};
    {
        axiom::Database db(config);
        Put(db, "seed", "preserved");
        axiom::WriteBatch batch;
        const std::string value(config.max_memtable_size / 4, 'v');
        // More payload than one configured shard, less than the whole set.
        for (size_t i = 0; i < config.num_memtables * 3; ++i) {
            const auto key = "large-" + std::to_string(i);
            Check(batch.Put(key, value));
            model[key] = value;
        }
        Check(db.Write(batch));
        Verify(db, model);
        batch.Clear();
        Check(batch.Put("unpublished-prefix", "absent"));
        Check(batch.Put("oversized-record", std::string(config.max_memtable_size + 1, 'x')));
        Require(db.Write(batch).IsInvalidArgument(), "oversized record unexpectedly fit a shard");
        Verify(db, model);
        Put(db, "after-refusal", "usable");
        model["after-refusal"] = "usable";
        db.ForceFlush();
        Require(axiom::DatabaseBatchTestPeer::WithinBudget(db), "capacity rollback escaped the pipeline budget");
    }
    {
        axiom::Database db(config);
        Verify(db, model);
    }
}

void ConcurrentVisibility(const axiom::DatabaseConfig& config) {
    axiom::Database db(config);
    Put(db, "pair-a", "old");
    Put(db, "pair-b", "old");
    axiom::WriteSequenceDomain::Lease older_lease;
    auto older = axiom::DatabaseBatchTestPeer::Reserve(db, older_lease);
    std::promise<void> prepared, release;
    auto reached = prepared.get_future();
    auto released = release.get_future().share();
    axiom::DatabaseBatchTestPeer::Hook(db, [&] { prepared.set_value(); released.wait(); });
    axiom::WriteBatch batch;
    Check(batch.Put("pair-a", "batch"));
    Check(batch.Put("pair-b", "batch"));
    auto writing = std::async(std::launch::async, [&] { return db.Write(batch); });
    const bool copied = reached.wait_for(5s) == std::future_status::ready;
    auto independent = std::async(std::launch::async, [&] {
        Put(db, "outside", "independent");
        return ReadEquals(db, "pair-a", "old") && ReadEquals(db, "pair-b", "old") &&
            ReadEquals(db, "outside", "independent");
    });
    const bool independent_ready = independent.wait_for(5s) == std::future_status::ready;
    release.set_value();
    const bool published_without_older = writing.wait_for(5s) == std::future_status::ready;
    if (!published_without_older) older.Complete(); // release all test-held dependencies on failure
    const auto status = writing.get();
    const bool independent_ok = independent.get();
    axiom::DatabaseBatchTestPeer::Hook(db, {});
    Require(copied && independent_ready && independent_ok,
            "private batch preparation blocked independent writes/reads or leaked partial state");
    Require(published_without_older, "batch waited for an unrelated old reservation");
    Check(status);
    Put(db, "seed", "later"); // ensure an active set for the delayed writer
    Require(axiom::DatabaseBatchTestPeer::PublishLate(db, older.first(), "pair-a"),
            "could not publish delayed older write");
    older.Complete();
    Require(ReadEquals(db, "pair-a", "batch") && ReadEquals(db, "pair-b", "batch"),
            "delayed older write replaced the batch winner");

    std::atomic<bool> stop{false}, failed{false};
    std::atomic<uint64_t> scans{0};
    std::thread reader([&] {
        try {
            const std::string start = "pair-a";
            while (!stop.load(std::memory_order_acquire)) {
                std::vector<axiom::Database::ScanRecord> rows;
                std::error_code error;
                if (!db.Scan(Bytes(start), start.size(), 2, rows, error) || error ||
                    rows.size() != 2 || rows[0].value != rows[1].value)
                    failed.store(true, std::memory_order_release);
                scans.fetch_add(1, std::memory_order_release);
            }
        } catch (...) { failed.store(true, std::memory_order_release); }
    });
    try {
        for (unsigned version = 0; version < 32; ++version) {
            batch.Clear();
            Check(batch.Put("pair-a", std::to_string(version)));
            Check(batch.Put("pair-b", std::to_string(version)));
            Check(db.Write(batch));
            if (version % 4 == 3) db.ForceFlush();
        }
    } catch (...) {
        stop.store(true, std::memory_order_release);
        reader.join();
        throw;
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    Require(scans.load() > 0 && !failed.load(), "Scan observed a partial batch");
    db.ForceFlush();
    Verify(db, {{"outside", "independent"}, {"pair-a", "31"}, {"pair-b", "31"}, {"seed", "later"}});
}

void SnapshotDuringPreparation(const axiom::DatabaseConfig& config) {
    axiom::Database db(config);
    Put(db, "a", "before"); Put(db, "b", "before");
    const auto protected_snapshot = db.GetSnapshot();
    for (bool older_pending : {false, true}) {
        axiom::WriteSequenceDomain::Lease older_lease;
        std::unique_ptr<axiom::WriteSequenceDomain::Reservation> older;
        if (older_pending) older.reset(new axiom::WriteSequenceDomain::Reservation(
            axiom::DatabaseBatchTestPeer::Reserve(db, older_lease)));
        std::promise<void> prepared, release;
        auto reached = prepared.get_future(); auto released = release.get_future().share();
        axiom::DatabaseBatchTestPeer::Hook(db, [&] { prepared.set_value(); released.wait(); });
        axiom::WriteBatch batch;
        const std::string value = older_pending ? "second" : "first";
        Check(batch.Put("a", value)); Check(batch.Put("b", value));
        auto writing = std::async(std::launch::async, [&] { return db.Write(batch); });
        const bool copied = reached.wait_for(5s) == std::future_status::ready;
        auto snapshotting = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
        const bool independent = snapshotting.wait_for(older_pending ? 50ms : 5s) == std::future_status::ready;
        release.set_value();
        const bool published = writing.wait_for(5s) == std::future_status::ready;
        if (older) older->Complete(); // Always release test-owned dependencies.
        Check(writing.get());
        const auto snapshot = snapshotting.get();
        axiom::DatabaseBatchTestPeer::Hook(db, {});
        Require(copied && published && independent != older_pending,
                "snapshot serialized with private preparation or fenced its older writer dependency");
        // A snapshot may establish its cut before or after the still-private
        // image. Check its actual exclusive sequence boundary, rather than
        // requiring the old drain/fence implementation's later linearization.
        std::vector<uint8_t> latest;
        uint64_t latest_sequence = 0;
        Check(db.GetWithSeq({}, "a", &latest, &latest_sequence));
        Require(std::string(latest.begin(), latest.end()) == value,
                "prepared batch did not publish its complete latest image");
        const std::string expected = latest_sequence < snapshot.read_before()
            ? value : (older_pending ? "first" : "before");
        const axiom::ReadOptions read{snapshot};
        for (bool flushed : {false, true}) {
            if (flushed) db.ForceFlush();
            for (const char* key : {"a", "b"}) {
                std::vector<uint8_t> actual;
                Check(db.Get(read, key, &actual));
                Require(std::string(actual.begin(), actual.end()) == expected,
                        "snapshot admitted a private batch or lost its retained version");
            }
        }
        // A new active owner after flush needs its own initial protection.
        Put(db, "a", "first"); Put(db, "b", "first");
        (void)db.GetSnapshot();
    }
}

void ParallelPreparation(const axiom::DatabaseConfig& config, bool pressured = false) {
    Model model{{"seed", "before"}};
    {
        axiom::Database db(config);
        Put(db, "seed", "before");
        const auto key_for = [&](unsigned id, size_t shard) {
            for (;;) {
                const auto key = "parallel-" + std::to_string(id++);
                if (!axiom::MemtableSet::KeyShardEnabled() ||
                    (axiom::MemSpanHash{}({Bytes(key), static_cast<uint32_t>(key.size())}) >> 32) %
                        config.num_memtables == shard) return key;
            }
        };
        // ForceFlush checks shard sizes in order before sealing. Keep shard0
        // published and unheld so it reaches the writer-token drain; otherwise
        // it legitimately waits on the paused shard's size lock first.
        const auto a = key_for(0, 1), b = key_for(1000, 0);
        Put(db, b, "before"); model[b] = "before";
        const auto initial_snapshot = db.GetSnapshot();
        // No generations are queued in this fresh fixture. Simulate slowdown
        // while retaining real writable capacity and unchanged pacing policy.
        if (pressured) {
            axiom::DatabaseBatchTestPeer::Pressure(db, config.flush_backlog_slowdown_sets);
            uint64_t pressure = 0;
            Require(db.GetIntProperty("axiom.write-pressure-percent", &pressure) && pressure >= 100,
                    "fixture failed to establish write slowdown");
        }
        axiom::WriteBatch first, second, refused;
        Check(first.Put(a, "private")); Check(first.Put(a, "first-final"));
        Check(second.Put(b, "second-final"));
        Check(refused.Put("must-remain-absent", "refused"));
        std::promise<void> prepared, release;
        auto reached = prepared.get_future(); auto released = release.get_future().share();
        std::atomic<unsigned> visits{0};
        axiom::DatabaseBatchTestPeer::Hook(db, [&] {
            if (visits.fetch_add(1) == 0) { prepared.set_value(); released.wait(); }
        });
        auto first_write = std::async(std::launch::async, [&] { return db.Write(first); });
        const bool copied = reached.wait_for(5s) == std::future_status::ready;
        auto second_write = std::async(std::launch::async, [&] { return db.Write(second); });
        const bool independent = second_write.wait_for(5s) == std::future_status::ready;
        auto snapshotting = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
        const bool snapshot_ready = snapshotting.wait_for(5s) == std::future_status::ready;
        if (pressured) axiom::DatabaseBatchTestPeer::Pressure(db, 0);
        auto exclusive = std::async(std::launch::async, [&] {
            auto lock = axiom::DatabaseBatchTestPeer::ExclusivePreparation(db);
            return true;
        });
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (!axiom::DatabaseBatchTestPeer::ExclusiveWaiters(db) &&
               std::chrono::steady_clock::now() < until) std::this_thread::yield();
        axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
        const auto refused_status = db.Write(no_wait, refused);
        auto flushing = std::async(std::launch::async, [&] { db.ForceFlush(); });
        const auto seal_until = std::chrono::steady_clock::now() + 5s;
        while (!axiom::DatabaseBatchTestPeer::ActiveSealed(db) &&
               std::chrono::steady_clock::now() < seal_until) std::this_thread::yield();
        const bool retirement_waited = axiom::DatabaseBatchTestPeer::ActiveSealed(db) &&
            flushing.wait_for(0ms) == std::future_status::timeout;
        release.set_value(); // Release every test-owned dependency before assertions.
        Check(first_write.get()); Check(second_write.get());
        const auto snapshot = snapshotting.get();
        Require(exclusive.get(), "exclusive preparation did not drain"); flushing.get();
        axiom::DatabaseBatchTestPeer::Hook(db, {});
        Require(copied && independent && snapshot_ready,
                "independent batch preparation/publication or snapshot registration serialized");
        Require(refused_status.IsBusy() && visits.load() == 2,
                "new preparation bypassed a waiting exclusive owner");
        Require(retirement_waited, "rotation retired a privately prepared batch's owner");
        std::vector<uint8_t> value;
        Require(db.Get(axiom::ReadOptions{snapshot}, a, &value).IsNotFound(),
                "snapshot admitted the batch that was still private");
        Check(db.Get(axiom::ReadOptions{snapshot}, b, &value));
        Require(std::string(value.begin(), value.end()) == "second-final",
                "snapshot lost the independent batch's publication");
        model[a] = "first-final"; model[b] = "second-final";
        Verify(db, model);
        // After flush, populate an active owner and exercise a batch that spans
        // key-selected shards. Shared preparation must roll back its prefix
        // before acquiring exclusive admission and publishing the whole batch.
        Put(db, "seed", "before");
        axiom::WriteBatch spanning;
        Check(spanning.Put(a, "spanning")); Check(spanning.Put(b, "spanning"));
        const auto generation = axiom::DatabaseBatchTestPeer::ActiveGeneration(db);
        Check(db.Write(spanning));
        Require(axiom::DatabaseBatchTestPeer::ActiveGeneration(db) == generation,
                "fitting spanning batch replaced its active generation");
        model[a] = "spanning"; model[b] = "spanning";
        Verify(db, model);
        Require(db.Get(axiom::ReadOptions{snapshot}, a, &value).IsNotFound(),
                "spanning retry exposed its rolled-back private prefix");
        Check(db.Get(axiom::ReadOptions{snapshot}, b, &value));
        Require(std::string(value.begin(), value.end()) == "second-final",
                "spanning retry changed a retained snapshot");
        Require(axiom::DatabaseBatchTestPeer::WithinBudget(db), "parallel batches exceeded the pipeline budget");
    }
    axiom::Database reopened(config); Verify(reopened, model);
}

void FittingWaitersRemainShared(const axiom::DatabaseConfig& config) {
    using namespace std::chrono_literals;
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(config);
    // Seed on a participating writer and keep its lease alive. A separate
    // seed writer would own one of the two fixture shards; scheduling could
    // then make both participants fall back to the same remaining shard.
    axiom::WriteBatch seed, first, second, refused;
    Check(seed.Put("admission-seed", "before"));
    Check(first.Put("admission-first", "after"));
    Check(second.Put("admission-second", "after"));
    Check(refused.Put("admission-refused", "absent"));
    std::promise<axiom::Status> seeded;
    std::promise<void> start_first;
    auto first_start = start_first.get_future().share();
    auto a = std::async(std::launch::async, [&] {
        seeded.set_value(db.Write(seed));
        first_start.wait();
        return db.Write(first);
    });
    const auto seed_status = seeded.get_future().get();
    auto blocker = Peer::ExclusivePreparation(db);
    std::promise<void> exclusive_entered, exclusive_release, prepared_release;
    auto release_exclusive = exclusive_release.get_future().share();
    auto release_prepared = prepared_release.get_future().share();
    auto exclusive = std::async(std::launch::async, [&] {
        auto ownership = Peer::ExclusivePreparation(db);
        exclusive_entered.set_value();
        release_exclusive.wait();
    });
    const auto waiting_until = std::chrono::steady_clock::now() + 5s;
    while (!Peer::ExclusiveWaiters(db) && std::chrono::steady_clock::now() < waiting_until)
        std::this_thread::yield();
    std::atomic<size_t> prepared{0};
    Peer::Hook(db, [&] { prepared.fetch_add(1); release_prepared.wait(); });
    start_first.set_value();
    auto b = std::async(std::launch::async, [&] { return db.Write(second); });
    const auto shared_until = std::chrono::steady_clock::now() + 5s;
    while (Peer::SharedWaiters(db) != 2 && std::chrono::steady_clock::now() < shared_until)
        std::this_thread::yield();
    const bool stayed_shared = Peer::SharedWaiters(db) == 2 && Peer::ExclusiveWaiters(db) == 1;
    axiom::WriteOptions no_wait; no_wait.no_slowdown = true;
    const auto rejected = db.Write(no_wait, refused);
    blocker.unlock();
    const bool priority = exclusive_entered.get_future().wait_for(5s) == std::future_status::ready;
    const bool protected_owner = prepared.load() == 0;
    exclusive_release.set_value();
    const auto parallel_until = std::chrono::steady_clock::now() + 5s;
    while (prepared.load() != 2 && std::chrono::steady_clock::now() < parallel_until)
        std::this_thread::yield();
    const bool independent = prepared.load() == 2;
    prepared_release.set_value(); // Release all test-owned dependencies before checks/joins.
    exclusive.get(); Check(a.get()); Check(b.get()); Peer::Hook(db, {}); Check(seed_status);
    Require(stayed_shared, "fitting callers perpetuated the exclusive preparation queue");
    Require(priority && protected_owner, "shared waiters bypassed a real exclusive owner");
    Require(independent, "fitting callers did not regain independent shared preparation");
    Require(rejected.IsBusy(), "no_slowdown waited behind shared admission");
    Verify(db, {{"admission-seed", "before"}, {"admission-first", "after"},
                {"admission-second", "after"}});
    Require(Peer::WithinBudget(db), "shared admission exceeded the pipeline budget");
}

void DirectPublication(const axiom::DatabaseConfig& config, bool fail_first) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(config);
    Model model{{"direct-a", "before"}, {"direct-delete", "before"},
                {"direct-b1", "before"}, {"direct-b2", "before"}};
    axiom::WriteBatch seed, first, second, later;
    for (const auto& [key, value] : model) Check(seed.Put(key, value));
    Check(first.Put("direct-a", "intermediate")); Check(first.Put("direct-a", "after"));
    Check(first.Delete("direct-delete"));
    Check(second.Put("direct-b1", "after")); Check(second.Put("direct-b2", "after"));
    Check(later.Put("direct-later", "after"));
    std::promise<axiom::Status> seeded, first_returned;
    std::promise<void> first_start, later_start;
    auto start_first = first_start.get_future().share();
    auto start_later = later_start.get_future().share();
    auto first_result = first_returned.get_future();
    // Reuse this writer for the seed, first publication and later append.
    // Its shard and lease stay identical across the held second publication.
    auto a = std::async(std::launch::async, [&] {
        seeded.set_value(db.Write(seed));
        start_first.wait();
        first_returned.set_value(db.Write(first));
        start_later.wait();
        return db.Write(later);
    });
    const auto seed_status = seeded.get_future().get();
    const auto old_snapshot = db.GetSnapshot();
    std::promise<void> first_entered, first_release, second_entered, second_release;
    auto first_reached = first_entered.get_future();
    auto second_reached = second_entered.get_future();
    auto release_first = first_release.get_future().share();
    auto release_second = second_release.get_future().share();
    std::atomic<size_t> prepared{0};
    Peer::Hook(db, [&] { prepared.fetch_add(1); });
    Peer::PublicationHook(db, [&](uint64_t records) {
        if (records == 3) {
            first_entered.set_value(); release_first.wait();
            if (fail_first) throw std::bad_alloc(); // Before the first visible image.
        } else if (records == 2) {
            second_entered.set_value(); release_second.wait();
        }
    });
    first_start.set_value();
    const bool fenced = first_reached.wait_for(5s) == std::future_status::ready;
    auto b = std::async(std::launch::async, [&] { return db.Write(second); });
    const auto ready_until = std::chrono::steady_clock::now() + 5s;
    while (prepared.load() != 2 && std::chrono::steady_clock::now() < ready_until)
        std::this_thread::yield();
    const bool independent = prepared.load() == 2;
    const bool private_image = ReadEquals(db, "direct-a", "before") &&
                               ReadEquals(db, "direct-b1", "before");
    auto snapshotting = std::async(std::launch::async, [&] { return db.GetSnapshot(); });
    const bool snapshot_waited = snapshotting.wait_for(50ms) == std::future_status::timeout;
    first_release.set_value();
    const bool returned = first_result.wait_for(5s) == std::future_status::ready;
    const bool second_fenced = second_reached.wait_for(5s) == std::future_status::ready;
    // The first owner must return and release its own shard while the second
    // publication is held. A later fitting caller can prepare on that shard.
    later_start.set_value();
    const auto later_until = std::chrono::steady_clock::now() + 5s;
    while (prepared.load() != 3 && std::chrono::steady_clock::now() < later_until)
        std::this_thread::yield();
    const bool released_shard = prepared.load() == 3;
    second_release.set_value(); // Release every fixture-owned dependency before joining/checking.
    const auto first_status = first_result.get(); Check(b.get()); Check(a.get()); Check(seed_status);
    const auto snapshot = snapshotting.get(); Peer::Hook(db, {}); Peer::PublicationHook(db, {});
    Require(fenced && independent && private_image && snapshot_waited && returned &&
            second_fenced && released_shard,
            "direct publication retained a completed owner or exposed private records");
    if (fail_first) Require(first_status.IsBusy(), "pre-publication failure did not roll back");
    else { Check(first_status); model["direct-a"] = "after"; model.erase("direct-delete"); }
    model["direct-b1"] = model["direct-b2"] = model["direct-later"] = "after";
    std::vector<uint8_t> a_value, b1, b2, deleted;
    Check(db.Get(axiom::ReadOptions{snapshot}, "direct-a", &a_value));
    Check(db.Get(axiom::ReadOptions{snapshot}, "direct-b1", &b1));
    Check(db.Get(axiom::ReadOptions{snapshot}, "direct-b2", &b2));
    const auto delete_status = db.Get(axiom::ReadOptions{snapshot}, "direct-delete", &deleted);
    Require(std::string(a_value.begin(), a_value.end()) == (fail_first ? "before" : "after") &&
            b1 == b2 && (fail_first ? delete_status.ok() : delete_status.IsNotFound()),
            "snapshot admitted a partial direct image or wrong same-key ordinal");
    Verify(db, model); db.ForceFlush(); Verify(db, model);
    for (const char* key : {"direct-a", "direct-delete", "direct-b1", "direct-b2"}) {
        std::vector<uint8_t> value;
        Check(db.Get(axiom::ReadOptions{old_snapshot}, key, &value));
        Require(std::string(value.begin(), value.end()) == "before", "direct publication lost protected history");
    }
    Require(Peer::WithinBudget(db), "direct publication exceeded the pipeline budget");
}
void DirectSequenceExhaustion(const axiom::DatabaseConfig& config) {
    using Peer = axiom::DatabaseBatchTestPeer;
    axiom::Database db(config);
    Put(db, "sequence-first", "before"); Put(db, "sequence-a", "before");
    Put(db, "sequence-b", "before"); Peer::ExhaustSoon(db);
    axiom::WriteBatch first, rejected;
    Check(first.Put("sequence-first", "after"));
    Check(rejected.Put("sequence-a", "intermediate"));
    Check(rejected.Put("sequence-a", "after")); Check(rejected.Delete("sequence-b"));
    Check(db.Write(first));
    Require(db.Write(rejected).IsInvalidArgument(), "sequence exhaustion did not reject the complete batch");
    Verify(db, {{"sequence-first", "after"}, {"sequence-a", "before"}, {"sequence-b", "before"}});
    Require(Peer::WithinBudget(db), "exhausted direct publication exceeded the pipeline budget");
}


} // namespace

int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-batch-" + std::to_string(getpid()));
    try {
        const std::string mode = argc == 2 ? argv[1] : "";
        if (argc == 2 && mode == "--parallel-keyshard") {
            // Alternate correctness fixture only; representative settings are
            // frozen independently by the workload's production preflight.
            setenv("AXIOM_MT_KEYSHARD", "1", 1);
            std::filesystem::create_directory(root);
            ParallelPreparation(Config((root / "parallel-keyshard").string(), ""));
            std::cout << "PASS parallel and spanning key-sharded batch preparation\n";
            return 0;
        }
        Require(argc <= 2 && (mode.empty() || mode == "--coalesced" || mode == "--fused"),
                "unknown test mode");
        std::filesystem::create_directory(root);
        ModelAndFailures(Config((root / "model").string(), mode));
        SharedGeneration(Config((root / "shared").string(), mode));
        CapacityAndRollback(Config((root / "capacity").string(), mode));
        ConcurrentVisibility(Config((root / "concurrent").string(), mode));
        SnapshotDuringPreparation(Config((root / "snapshot-preparation").string(), mode));
        ParallelPreparation(Config((root / "parallel-preparation").string(), mode));
        ParallelPreparation(Config((root / "pressured-preparation").string(), mode), true);
        FittingWaitersRemainShared(Config((root / "shared-admission").string(), mode));
        DirectPublication(Config((root / "direct-publication").string(), mode), false);
        DirectPublication(Config((root / "direct-rollback").string(), mode), true);
        DirectSequenceExhaustion(Config((root / "direct-sequence").string(), mode));
        WalAtomicBatch(Config((root / "wal").string(), mode));
        std::cout << "PASS atomic batch model, rejection, independent publication, scans and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
