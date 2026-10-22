#include "database.h"
#include "axiom/write_batch.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct WriteStallTestPeer {
    static void Pressure(Database& db, size_t count) {
        db.immutable_memtable_sets_.store(count);
    }
    static auto HoldTable(Database& db) {
        return std::unique_lock<std::shared_mutex>(
            db.active_memtable_set_.load()->GetMemtables().front()->rw_lock_);
    }
    static auto HoldRotation(Database& db) {
        return std::unique_lock<std::shared_mutex>(db.active_set_mutex_);
    }
    static auto HoldPrepared(Database& db) {
        return std::unique_lock<std::mutex>(db.memtable_prepare_mutex_);
    }
    static auto HoldBatch(Database& db) {
        return db.LockBatchPreparation();
    }
    static MemtableSet* PinEmpty(Database& db) {
        // A batch leaves no active point-write generation; ForceFlush does
        // not create one when there was no active set to flush.
        db.EnsureActiveMemtableSet();
        std::lock_guard<std::shared_mutex> lock(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load();
        if (!set || set->GetSequenceRange()) throw std::runtime_error("expected an empty active set");
        set->AddReader();
        return set;
    }
    static void Hook(Database& db, std::function<void()> hook) {
        db.batch_prepared_test_hook_ = std::move(hook);
    }
    static bool WithinBudget(Database& db) {
        const auto snapshot = db.memtable_budget_->GetSnapshot();
        return snapshot.reserved_bytes + snapshot.cache_reserved_bytes <= snapshot.memtable_limit_bytes &&
               snapshot.peak_reserved_bytes <= snapshot.memtable_limit_bytes;
    }
    static auto Publication(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.BeginPublication(db.next_sequence_number_, lease, 2);
    }
    static MemtableSet* Seal(Database& db) {
        auto* set = db.active_memtable_set_.load();
        set->Lock();
        return set;
    }
    static auto& Announce(Database& db, HazardSlotDomain<MemtableSet>::Lease& lease) {
        return db.writer_hazards_.Acquire(lease).value;
    }
    static uint64_t WalPosition(Database& db) {
        return db.wal_ring_enq_.position.load();
    }
    static auto& NextWalCellSequence(Database& db) {
        const uint64_t pos = WalPosition(db);
        return db.wal_ring_[pos & (Database::kWalRingCells - 1)].seq;
    }
};
} // namespace axiom

namespace {
using namespace std::chrono_literals;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
void Read(axiom::Database& db, const std::string& key, bool found,
          const std::string& expected = {}) {
    std::vector<uint8_t> bytes;
    std::error_code error;
    const bool actual = db.Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), bytes, error);
    Require(!error && actual == found, "write admission changed key presence");
    if (found) Require(std::string(bytes.begin(), bytes.end()) == expected,
                       "write admission changed value bytes");
}
uint64_t Property(axiom::Database& db, const char* name) {
    uint64_t value = UINT64_MAX;
    Require(db.GetIntProperty(name, &value), "write-stall property is absent");
    return value;
}
template<class Function> void Retry(Function&& function) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    for (;;) {
        const auto status = function();
        if (status.ok()) return;
        if (!status.IsBusy()) Check(status);
        Require(std::chrono::steady_clock::now() < deadline,
                "no_slowdown retries made no progress");
        std::this_thread::sleep_for(1ms);
    }
}
template<class Lock, class Function> void WhileHeld(Lock&& acquire, Function&& operation,
                                                  bool expect_busy = true) {
    std::promise<void> entered, release;
    auto released = release.get_future();
    std::thread holder([&] {
        auto held = acquire();
        entered.set_value();
        released.wait();
    });
    entered.get_future().wait();
    auto attempt = std::async(std::launch::async, operation);
    const bool returned = attempt.wait_for(500ms) == std::future_status::ready;
    release.set_value();
    holder.join();
    const auto result = attempt.get();
    Require(returned && (expect_busy ? result.IsBusy() : result.ok()),
            "no_slowdown did not respect the actual admission dependency");
}
axiom::DatabaseConfig Config(const std::string& path, bool wal, const std::string& mode) {
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = !wal;
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 128u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 128;
    c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1;
    c.flush_backlog_stop_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.merge_partitions = 2;
    c.k_l0 = c.k_general = 4;
    c.trlmap_bit_space_power = 12;
    c.malloc_trim_interval_ms = 0;
    c.coalesced_l0_flush = mode == "--coalesced";
    c.fused_l0_promotion = mode == "--fused";
    return c;
}
void Run(const axiom::DatabaseConfig& config) {
    axiom::WriteOptions now;
    now.no_slowdown = true;
    constexpr size_t records = 10000;
    const std::string value(128, 'v');
    {
        axiom::Database db(config);
        Retry([&] { return db.Put(now, "keep", "old"); });
        axiom::WriteOptions sync;
        sync.sync = true;
        if (config.disable_wal)
            Require(db.Put(sync, "keep", "wrong").IsInvalidArgument(), "sync accepted with WAL disabled");
        else Check(db.Put(sync, "keep", "old"));
        uint64_t untouched = 71;
        Require(!db.GetIntProperty("unknown", &untouched) && untouched == 71 &&
                !db.GetIntProperty("axiom.is-write-stopped", nullptr), "invalid property modified output");
        const auto start_rejections = Property(db, "axiom.no-slowdown-rejections");
        const auto wal_before = axiom::WriteStallTestPeer::WalPosition(db);
        // There are no queued/in-flight generations in this fresh database.
        axiom::WriteStallTestPeer::Pressure(db, 2);
        const bool stopped = Property(db, "axiom.is-write-stopped") == 1;
        const auto put = db.Put(now, "rejected-pressure", "bad");
        const auto erase = db.Delete(now, "keep");
        axiom::WriteStallTestPeer::Pressure(db, 0);
        Require(stopped && put.IsBusy() && erase.IsBusy(), "pressure did not reject both write types");
        Require(Property(db, "axiom.no-slowdown-rejections") == start_rejections + 2,
                "rejection property lost writes");
        Read(db, "keep", true, "old");
        Read(db, "rejected-pressure", false);

        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldTable(db); },
                  [&] { return db.Put(now, "rejected-table", "bad"); });
        Read(db, "rejected-table", false);
        {
            axiom::WriteSequenceDomain::Lease lease;
            auto publication = axiom::WriteStallTestPeer::Publication(db, lease);
            Require(db.Put(now, "rejected-publication", "bad").IsBusy(),
                    "unfinished batch did not reject nonblocking point write");
        }
        Read(db, "rejected-publication", false);
        Require(axiom::WriteStallTestPeer::WalPosition(db) == wal_before,
                "pressure, table or publication refusal logged a rejected write");
        if (!config.disable_wal) {
            const auto pos = axiom::WriteStallTestPeer::WalPosition(db);
            auto& cell = axiom::WriteStallTestPeer::NextWalCellSequence(db);
            Require(cell.load() == pos, "next WAL cell is unexpectedly unavailable");
            cell.store(pos + 2); // Neither a free cell nor a published drainer entry.
            const auto status = db.Put(now, "rejected-wal", "bad");
            cell.store(pos);
            Require(status.IsBusy() && axiom::WriteStallTestPeer::WalPosition(db) == pos,
                    "failed WAL admission consumed a position");
            Read(db, "rejected-wal", false);
            Require(db.Put(now, "too-large-wal", std::string(65536, 'v')).IsNotSupported(),
                    "oversized nonblocking WAL mode was silently accepted");
            // Repeat at rotation admission. The queue entry and WAL cursor
            // must both roll back; a later retry must still flush old data.
            axiom::WriteStallTestPeer::Seal(db);
            cell.store(pos + 2);
            const auto rotate = db.Put(now, "rejected-wal-rotation", "bad");
            cell.store(pos);
            Require(rotate.IsBusy() && axiom::WriteStallTestPeer::WalPosition(db) == pos,
                    "failed WAL rotation consumed a position");
        }
        auto* sealed = axiom::WriteStallTestPeer::Seal(db);
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldRotation(db); },
                  [&] { return db.Put(now, "rejected-rotation", "bad"); });
        axiom::HazardSlotDomain<axiom::MemtableSet>::Lease lease;
        auto& hazard = axiom::WriteStallTestPeer::Announce(db, lease);
        hazard.store(sealed);
        const auto pinned = db.Put(now, "rejected-writer", "bad");
        hazard.store(nullptr);
        Require(pinned.IsBusy(), "rotation waited for a pinned writer");
        Read(db, "rejected-rotation", false);
        Read(db, "rejected-writer", false);
        // Only nonblocking writers drive rotation and prepared-set requests.
        // Requiring another ordinary writer would leave this loop stuck.
        for (size_t i = 0; i < records; ++i)
            Retry([&] { return db.Put(now, "key-" + std::to_string(i), value); });
        Retry([&] { return db.Delete(now, "keep"); });
        Retry([&] { return db.Put(now, "", ""); });
        db.ForceFlush();
        Read(db, "keep", false);
    }
    {
        axiom::Database db(config);
        Read(db, "keep", false);
        Read(db, "", true, "");
        for (const char* key : {"rejected-pressure", "rejected-table", "rejected-publication",
                               "rejected-wal", "rejected-wal-rotation", "rejected-rotation",
                               "rejected-writer", "too-large-wal"})
            Read(db, key, false);
        for (size_t i = 0; i < records; ++i) Read(db, "key-" + std::to_string(i), true, value);
    }
}

void RangeBatches(const axiom::DatabaseConfig& config) {
    axiom::WriteOptions now;
    now.no_slowdown = true;
    {
        axiom::Database db(config);
        axiom::WriteBatch batch;
        Check(batch.Put("left", "old"));
        Check(batch.Put("right", "old"));
        Check(batch.DeleteRange("unused-range-a", "unused-range-z"));
        axiom::WriteOptions sync;
        sync.sync = true;
        Require(db.Write(sync, batch).IsInvalidArgument(), "sync batch accepted with WAL disabled");
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldBatch(db); },
                  [&] { return db.Write(now, batch); });
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldPrepared(db); },
                  [&] { return db.Write(now, batch); });
        Read(db, "left", false);

        // Publication cannot wait for a reader of its empty predecessor.
        // The owner stays charged until the reader leaves and a worker reaps it.
        auto* pinned = axiom::WriteStallTestPeer::PinEmpty(db);
        struct Reader {
            axiom::MemtableSet* set;
            ~Reader() { if (set) set->ReleaseReader(); }
        } reader{pinned};
        auto first = std::async(std::launch::async, [&] { Retry([&] { return db.Write(now, batch); }); });
        const bool returned = first.wait_for(2s) == std::future_status::ready;
        if (!returned) { reader.set->ReleaseReader(); reader.set = nullptr; }
        first.get();
        Require(returned, "batch waited for its empty predecessor's reader");
        Require(Property(db, "axiom.retired-empty-memtable-sets") == 1 &&
                axiom::WriteStallTestPeer::WithinBudget(db), "retired empty owner is unaccounted");
        Read(db, "left", true, "old");
        Read(db, "right", true, "old");
        const auto drained_deadline = std::chrono::steady_clock::now() + 5s;
        while ((Property(db, "axiom.immutable-memtable-sets") != 0 ||
                Property(db, "axiom.is-write-slowed") != 0) &&
               std::chrono::steady_clock::now() < drained_deadline)
            std::this_thread::sleep_for(1ms);
        Require(Property(db, "axiom.immutable-memtable-sets") == 0 &&
                Property(db, "axiom.is-write-slowed") == 0,
                "test did not isolate retired-owner admission from write pressure");
        batch.Clear();
        Check(batch.Put("left", "new"));
        Check(batch.Delete("right"));
        Check(batch.DeleteRange("unused-range-a", "unused-range-z"));
        Require(db.Write(now, batch).IsBusy(), "second batch bypassed the retired-owner bound");
        Read(db, "left", true, "old");
        Read(db, "right", true, "old");
        reader.set->ReleaseReader();
        reader.set = nullptr;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        // Require worker reclamation with no further batch call to do it.
        while (Property(db, "axiom.retired-empty-memtable-sets") != 0 &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
        Require(Property(db, "axiom.retired-empty-memtable-sets") == 0,
                "worker did not return the retired generation's reservation");
        Retry([&] { return db.Write(now, batch); });
        Read(db, "left", true, "new");
        Read(db, "right", false);
        db.ForceFlush();

        // Refusal after private copying must reopen the active predecessor.
        axiom::HazardSlotDomain<axiom::MemtableSet>::Lease lease;
        auto& hazard = axiom::WriteStallTestPeer::Announce(db, lease);
        auto* empty = axiom::WriteStallTestPeer::PinEmpty(db);
        reader.set = empty;
        hazard.store(empty);
        bool prepared = false;
        axiom::WriteStallTestPeer::Hook(db, [&] { prepared = true; });
        const auto prepared_deadline = std::chrono::steady_clock::now() + 5s;
        bool refused = true;
        while (!prepared && std::chrono::steady_clock::now() < prepared_deadline) {
            refused = refused && db.Write(now, batch).IsBusy();
            if (!refused) break;
            std::this_thread::sleep_for(1ms);
        }
        hazard.store(nullptr);
        axiom::WriteStallTestPeer::Hook(db, {});
        Require(prepared && refused && !empty->IsLocked(), "failed batch seal did not reopen its owner");
        reader.set->ReleaseReader();
        reader.set = nullptr;
        Retry([&] { return db.Put(now, "point-after-rejection", "ok"); });
    }
    {
        axiom::Database db(config);
        Read(db, "left", true, "new");
        Read(db, "right", false);
        Read(db, "point-after-rejection", true, "ok");
    }
}

void PointBatches(const axiom::DatabaseConfig& config) {
    axiom::WriteOptions now;
    now.no_slowdown = true;
    {
        axiom::Database db(config);
        Retry([&] { return db.Put(now, "left", "old"); });
        axiom::WriteBatch batch;
        Check(batch.Put("left", "new"));
        Check(batch.Put("right", "new"));
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldBatch(db); },
                  [&] { return db.Write(now, batch); });
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldTable(db); },
                  [&] { return db.Write(now, batch); });
        Read(db, "left", true, "old");
        Read(db, "right", false);
        // A fitting append pins the writable owner through its writer token;
        // it need not wait for an unrelated holder of the rotation mutex.
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldRotation(db); },
                  [&] { return db.Write(now, batch); }, false);
        // Once that owner is sealed, capacity really does require rotation.
        auto* sealed = axiom::WriteStallTestPeer::Seal(db);
        WhileHeld([&] { return axiom::WriteStallTestPeer::HoldRotation(db); },
                  [&] { return db.Write(now, batch); });
        sealed->ReopenAfterFailedSeal();
        // Available active capacity does not depend on preparing a successor.
        {
            auto held = axiom::WriteStallTestPeer::HoldPrepared(db);
            Check(db.Write(now, batch));
        }
        Require(Property(db, "axiom.immutable-memtable-sets") == 0 &&
                Property(db, "axiom.retired-empty-memtable-sets") == 0,
                "point batch created a private generation or retired its active owner");
        Read(db, "left", true, "new");
        Read(db, "right", true, "new");
        db.ForceFlush();
    }
    {
        axiom::Database db(config);
        Read(db, "left", true, "new");
        Read(db, "right", true, "new");
    }
}
} // namespace

int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
                      ("axiom-write-stalls-" + std::to_string(getpid()));
    try {
        Require(!std::filesystem::exists(root), "test evidence directory already exists");
        const std::string mode = argc > 1 ? argv[1] : "";
        Run(Config((root / "nowal").string(), false, mode));
        Run(Config((root / "wal").string(), true, mode));
        RangeBatches(Config((root / "range-batches").string(), false, mode));
        PointBatches(Config((root / "point-batches").string(), false, mode));
        std::cout << "PASS no_slowdown admission, rejection, retries and clean reopen; retained "
                  << root << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << "; retained " << root << '\n';
        return 1;
    }
}
