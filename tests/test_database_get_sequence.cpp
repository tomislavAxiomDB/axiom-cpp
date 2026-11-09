#include "database.h"
#include "axiom/write_batch.h"

#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace axiom {
struct DatabaseSequenceReadTestPeer {
    // Test writers are serialized; background maintenance reserves no writes.
    static uint64_t Next(const Database& db) {
        return db.next_sequence_number_.load(std::memory_order_acquire);
    }
    static bool ResolvedReadAvoidsSchedulingLocks(Database& db) {
        constexpr uint16_t logical = UINT16_MAX; // Private resolver fixture only.
        uint16_t physical;
        {
            Database::MetadataWriteGuard lock(db);
            if (db.bucket_metadata_.size() != 1) return false;
            physical = db.bucket_metadata_.begin()->first;
            if (db.run_generation_bindings_.contains(logical)) return false;
            db.run_generation_bindings_[logical] = physical;
        }
        const auto check = [&](auto& mutex, const char* name) {
            std::unique_lock held(mutex);
            std::promise<void> entered;
            auto started = entered.get_future();
            auto query = std::async(std::launch::async, [&] {
                Database::ReadMetadataDomain::Lease lease;
                Database::ReadMetadataDomain::Guard view(db.read_metadata_, lease);
                std::vector<uint16_t> candidates{logical};
                absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8> leases;
                bool unresolved = false;
                entered.set_value();
                db.ResolveReadLeases(*view, reinterpret_cast<const uint8_t*>("a"), 1,
                                    candidates.data(), candidates.size(), leases, unresolved);
                return !unresolved && leases.size() == 1 && leases.front()->bucket_number == physical;
            });
            started.wait();
            const bool independent = query.wait_for(std::chrono::seconds(1)) ==
                                     std::future_status::ready;
            held.unlock(); // Drain even when checking the blocked baseline.
            const bool correct = query.get();
            if (!independent) std::cerr << "resolved read waited on " << name << '\n';
            return independent && correct;
        };
        const bool compaction = check(db.compacting_mutex_, "compaction-state mutex");
        const bool allocator = check(db.bucket_id_allocator_->mutex_, "bucket allocator mutex");
        const bool metadata = check(db.bucket_metadata_mutex_, "metadata publication mutex");
        const bool lifetime = check(db.routed_resolver_lifetime_mutex_, "resolver lifetime mutex");
        {
            Database::MetadataWriteGuard lock(db);
            db.run_generation_bindings_.erase(logical);
        }
        return compaction && allocator && metadata && lifetime;
    }
};
} // namespace axiom

namespace {
using axiom::Database;
using Peer = axiom::DatabaseSequenceReadTestPeer;
using Model = std::map<std::string, std::pair<std::string, uint64_t>>;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
const uint8_t* Bytes(const std::string& value) {
    return reinterpret_cast<const uint8_t*>(value.data());
}
void CheckStatus(const axiom::Status& status) {
    Require(status.ok(), status.ToString());
}
uint64_t Put(Database& db, const std::string& key, const std::string& value) {
    const auto sequence = Peer::Next(db);
    const auto error = db.Put(Bytes(key), key.size(), Bytes(value), value.size());
    if (error) throw std::system_error(error);
    return sequence;
}
void Check(Database& db, const std::string& key, bool found,
           const std::string& expected, uint64_t expected_sequence) {
    std::vector<uint8_t> value{0xff};
    uint64_t sequence = 12345;
    std::error_code error = std::make_error_code(std::errc::io_error);
    const bool result = db.GetWithSeq(Bytes(key), key.size(), value, sequence, error);
    Require(!error && result == found, "GetWithSeq presence/error mismatch");
    Require(std::string(value.begin(), value.end()) == expected, "GetWithSeq value mismatch");
    Require(sequence == expected_sequence, "GetWithSeq sequence mismatch: expected " +
            std::to_string(expected_sequence) + ", got " + std::to_string(sequence));
}
void Verify(Database& db, const Model& model) {
    for (const auto& [key, record] : model)
        Check(db, key, true, record.first, record.second);
}
axiom::DatabaseConfig Config(const std::string& path, const std::string& mode) {
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = true;
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.num_memtables = 2;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.max_immutable_memtable_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = mode == "--fused" ? 1 : 2;
    c.num_compaction_threads = 1;
    c.merge_partitions = 2;
    c.k_l0 = 16;
    c.k_general = 16;
    c.l0_max_generations = 4;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0;
    c.coalesced_l0_flush = mode == "--coalesced";
    c.fused_l0_promotion = mode == "--fused";
    return c;
}

void OrderedRecords(const axiom::DatabaseConfig& config) {
    Model live;
    uint64_t point_delete = 0, range_delete = 0;
    {
        Database db(config);
        Check(db, "missing", false, "", Database::kNoRecordSequence);
        live[""] = {"", Put(db, "", "")};
        live["a"] = {"old", Put(db, "a", "old")};
        live["edge"] = {"outside", Put(db, "edge", "outside")};
        Put(db, "b", "removed");
        point_delete = Peer::Next(db);
        Require(!db.Delete(Bytes("b"), 1), "point delete failed");
        Check(db, "b", false, "", point_delete);
        Verify(db, live);

        axiom::WriteBatch batch;
        const uint64_t base = Peer::Next(db);
        CheckStatus(batch.Put("a", "first"));
        CheckStatus(batch.Delete("a"));
        CheckStatus(batch.Put("a", "last"));
        CheckStatus(batch.Put("c", "temporary"));
        CheckStatus(batch.DeleteRange("c", "edge"));
        CheckStatus(batch.Put("d", ""));
        CheckStatus(db.Write(batch));
        live["a"] = {"last", base + 2};
        live["d"] = {"", base + 5};
        range_delete = base + 4;
        Verify(db, live);
        Check(db, "c", false, "", range_delete);
        Check(db, "covered-without-point", false, "", range_delete);
        Check(db, "b", false, "", point_delete);
        // Continuation bytes must not substitute the run's maximum sequence.
        const std::string long_key(5000, 'x'), long_value(19000, '\0');
        live[long_key] = {long_value, Put(db, long_key, long_value)};
        live["z"] = {"newer", Put(db, "z", "newer")};
        Verify(db, live);
        db.ForceFlush();
        Verify(db, live);
        Check(db, "b", false, "", point_delete);
        Check(db, "c", false, "", range_delete);
    }
    Database reopened(config);
    Verify(reopened, live);
    Check(reopened, "b", false, "", point_delete);
    Check(reopened, "c", false, "", range_delete);
    Check(reopened, "missing", false, "", Database::kNoRecordSequence);
    const auto sequence = Put(reopened, "c", "");
    Require(sequence > range_delete, "reopen did not restore the sequence clock");
    Check(reopened, "c", true, "", sequence);
}

void CompactedRecords(axiom::DatabaseConfig config) {
    config.k_l0 = config.k_general = 4;
    Model live;
    {
        Database db(config);
        for (unsigned generation = 0; generation < 24; ++generation) {
            for (unsigned n = 0; n < 128; ++n) {
                if (generation != 0 && n % 3 != generation % 3) continue;
                std::string key{static_cast<char>(n >> 8), static_cast<char>(n)};
                std::string value(128 + n % 9, static_cast<char>(generation));
                live[key] = {value, Put(db, key, value)};
            }
            db.ForceFlush();
            Verify(db, live);
        }
        db.Shutdown();
        Require(db.GetCompactionConcurrencyStats().visibility_transitions != 0,
                "fixture did not compact any runs");
    }
    Database reopened(config);
    Verify(reopened, live);
}

void LegacyRecords(axiom::DatabaseConfig config) {
    config.record_format_version = axiom::kLegacyRecordFormat;
    config.num_memtables = 1;
    config.num_flush_sort_threads = 1;
    config.coalesced_l0_flush = config.fused_l0_promotion = false;
    uint64_t synthetic = 0;
    {
        Database db(config);
        const auto first = Put(db, "a", "one");
        Check(db, "a", true, "one", first);
        synthetic = Put(db, "b", "two");
        db.ForceFlush();
        Check(db, "a", true, "one", synthetic);
        Check(db, "b", true, "two", synthetic);
    }
    Database reopened(config);
    Check(reopened, "a", true, "one", synthetic);
    Check(reopened, "b", true, "two", synthetic);
}

void CoveredRunPruning(const axiom::DatabaseConfig& config) {
    Database db(config);
    Put(db, "x", "covered");
    const auto endpoint = Put(db, "y", "exclusive end");
    db.ForceFlush();
    const auto marker = Peer::Next(db);
    CheckStatus(db.DeleteRange("w", "y"));
    db.ForceFlush();
    const auto before = db.GetReadStats();
    Check(db, "x", false, "", marker);
    const auto after = db.GetReadStats();
    Require(after.bucket_probes == before.bucket_probes &&
            after.page_reads == before.page_reads,
            "a newer covering marker must avoid probing older point runs");
    Check(db, "y", true, "exclusive end", endpoint);
    const auto newer = Put(db, "x", "newer");
    db.ForceFlush();
    Check(db, "x", true, "newer", newer);
    const auto deletion = Peer::Next(db);
    Require(!db.Delete(Bytes("x"), 1), "newer point deletion failed");
    db.ForceFlush();
    Check(db, "x", false, "", deletion);
}
} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-get-sequence-" + std::to_string(getpid()));
    try {
        if (mode == "--resolve-no-scheduling-locks") {
            Database db(Config((root / "resolve").string(), ""));
            Put(db, "a", "one");
            db.ForceFlush();
            Require(Peer::ResolvedReadAvoidsSchedulingLocks(db),
                    "resolved reads depend on unrelated scheduler bookkeeping");
            return 0;
        }
        OrderedRecords(Config((root / "ordered").string(), mode));
        CompactedRecords(Config((root / "compacted").string(), mode));
        LegacyRecords(Config((root / "legacy").string(), mode));
        CoveredRunPruning(Config((root / "covered-routed").string(), mode));
        auto fallback = Config((root / "covered-fallback").string(), mode);
        fallback.trlmap_routed_reads = false;
        CoveredRunPruning(fallback);
        std::cout << "PASS record sequences through batches, deletion, flush, compaction and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
