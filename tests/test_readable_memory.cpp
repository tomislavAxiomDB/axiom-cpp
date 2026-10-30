#include "database.h"
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct ReadableMemoryTestPeer {
    struct Pin {
        Database::ReadableMemoryDomain::Lease lease;
        Database::ReadableMemoryDomain::Guard guard;
        explicit Pin(Database& db) : guard(db.readable_memory_, lease) {}
    };
    static auto HoldMetadata(Database& db) { return std::unique_lock<std::shared_mutex>(db.bucket_metadata_mutex_); }
    static auto HoldQueue(Database& db) { return std::unique_lock<std::mutex>(db.flush_queue_mutex_); }
    static bool HasRotated(Database& db) {
        Pin pin(db); return pin.guard.get() && !pin.guard->sets.empty();
    }
    static auto PinRotated(Database& db) { return std::make_unique<Pin>(db); }
    static bool ReadHeld(Pin& pin, const std::string& key, const std::string& expected) {
        if (!pin.guard.get()) return false;
        for (auto* set : pin.guard->sets) for (auto* table : set->GetMemtables()) {
            std::vector<uint8_t> value; uint64_t sequence;
            if (table->GetWithSeq(reinterpret_cast<const uint8_t*>(key.data()), key.size(), value, sequence) &&
                std::string(value.begin(), value.end()) == expected) return true;
        }
        return false;
    }
};
}
namespace {
using namespace std::chrono_literals;
using Peer = axiom::ReadableMemoryTestPeer;
void Check(bool yes, const char* why) { if (!yes) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
template<class Predicate> bool Await(Predicate predicate) {
    const auto until = std::chrono::steady_clock::now() + 5s;
    do { if (predicate()) return true; std::this_thread::sleep_for(1ms); }
    while (std::chrono::steady_clock::now() < until);
    return false;
}
void Put(axiom::Database& db, const std::string& key, const std::string& value) {
    const auto error = db.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const uint8_t*>(value.data()), value.size());
    if (error) throw std::system_error(error);
}
void Read(axiom::Database& db, const axiom::Snapshot& snapshot) {
    axiom::ReadOptions options; options.snapshot = snapshot;
    std::vector<uint8_t> value;
    Ok(db.Get(options, "key", &value));
    Check(std::string(value.begin(), value.end()) == "new", "point value mismatch");
    const axiom::Slice keys[] = {"key", "anchor", "absent"};
    std::vector<uint8_t> values[3]; axiom::Status statuses[3];
    Ok(db.MultiGet(options, keys, 3, values, statuses));
    Ok(statuses[0]); Ok(statuses[1]);
    Check(std::string(values[0].begin(), values[0].end()) == "new" &&
          std::string(values[1].begin(), values[1].end()) == "old" && statuses[2].IsNotFound(),
          "MultiGet values/absence mismatch");
}
void Run(const std::string& path) {
    // Bounded correctness fixture only; never a representative benchmark profile.
    axiom::DatabaseConfig config;
    config.data_directory = path; config.disable_wal = true;
    config.size_tiered = true; config.fixed_run_size = true;
    config.num_memtables = 1; config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10; config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 64; config.max_immutable_memtable_sets = 2;
    config.flush_backlog_slowdown_sets = 1; config.flush_backlog_stop_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 1; config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1; config.merge_partitions = 1;
    config.k_l0 = 16; config.k_general = 16; config.l0_max_generations = 16;
    config.trlmap_bit_space_power = 12; config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0; config.page_cache_bytes = 0;
    {
        axiom::Database db(config);
        Put(db, "anchor", "old"); const auto before = db.GetSnapshot();
        Put(db, "key", "new"); const auto snapshot = db.GetSnapshot();
        std::future<void> flush;
        auto metadata = Peer::HoldMetadata(db);
        flush = std::async(std::launch::async, [&] { db.ForceFlush(); });
        const bool rotated = Await([&] { return Peer::HasRotated(db); });
        if (!rotated) metadata.unlock();
        Check(rotated, "production flush did not publish readable membership");
        auto held = Peer::PinRotated(db);
        Check(Peer::ReadHeld(*held, "key", "new"), "held rotated owner missing value");
        auto queue = Peer::HoldQueue(db);
        auto read = std::async(std::launch::async, [&] {
            Read(db, snapshot);
            bool changed = false; const axiom::Slice key("key"), anchor("anchor");
            // This fixture has no concurrent key writers; exact-key exclusion
            // required by the production commit validation entry point holds.
            Ok(db.HasWritesSinceLocked(&key, 1, before, &changed));
            Check(changed, "memory conflict was missed");
            Ok(db.HasWritesSinceLocked(&anchor, 1, before, &changed));
            Check(!changed, "unchanged key reported a conflict");
            auto iterator = db.NewIterator(axiom::ReadOptions{snapshot});
            iterator->SeekToFirst(); size_t count = 0;
            while (iterator->Valid()) { ++count; iterator->Next(); }
            Ok(iterator->status()); Check(count == 2, "memory scan lost a row");
        });
        const bool independent = read.wait_for(2s) == std::future_status::ready;
        if (!independent) { queue.unlock(); metadata.unlock(); held.reset(); }
        read.get();
        Check(independent, "reads serialized behind the held scheduler queue");
        queue.unlock(); metadata.unlock();
        const bool withdrawn = Await([&] { return !Peer::HasRotated(db); });
        if (!withdrawn) held.reset();
        Check(withdrawn, "completed flush did not withdraw memory membership");
        const bool retained = flush.wait_for(0ms) != std::future_status::ready;
        const bool intact = Peer::ReadHeld(*held, "key", "new");
        auto newer = std::async(std::launch::async, [&] { Read(db, snapshot); });
        const bool new_reads = newer.wait_for(2s) == std::future_status::ready;
        held.reset(); // Reclamation must finish without another publication.
        newer.get(); flush.get();
        Check(retained && intact, "withdrawal reclaimed an existing reader's memory");
        Check(new_reads, "new reads waited for an old memory reader");
        Read(db, snapshot);
    }
    { axiom::Database restored(config); Read(restored, restored.GetSnapshot()); }
}
}
int main() {
    const auto path = std::filesystem::temp_directory_path() /
        ("axiom-readable-memory-" + std::to_string(getpid()));
    try {
        std::filesystem::remove_all(path);
        Run(path.string()); std::filesystem::remove_all(path);
        std::cout << "readable memory independence PASS\n";
    } catch (const std::exception& error) {
        std::cerr << "readable memory independence FAIL: " << error.what() << '\n'; return 1;
    }
}
