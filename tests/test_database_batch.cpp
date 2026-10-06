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

void WalRejection(axiom::DatabaseConfig config) {
    config.disable_wal = false;
    axiom::Database db(config);
    axiom::WriteBatch batch;
    Check(batch.Put("a", "one"));
    Check(batch.Put("b", "two"));
    Require(db.Write(batch).IsNotSupported(), "WAL batch silently used point framing");
    Verify(db, {});
    Put(db, "ordinary", "still works");
    db.ForceFlush();
    Verify(db, {{"ordinary", "still works"}});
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
} // namespace

int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-batch-" + std::to_string(getpid()));
    try {
        const std::string mode = argc == 2 ? argv[1] : "";
        Require(argc <= 2 && (mode.empty() || mode == "--coalesced" || mode == "--fused"),
                "unknown test mode");
        std::filesystem::create_directory(root);
        ModelAndFailures(Config((root / "model").string(), mode));
        ConcurrentVisibility(Config((root / "concurrent").string(), mode));
        WalRejection(Config((root / "wal").string(), mode));
        std::cout << "PASS atomic batch model, rejection, independent publication, scans and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
