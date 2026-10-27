#include "database.h"
#include "axiom/write_batch.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct DatabaseRangeDeleteTestPeer {
    static auto Reserve(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.Reserve(db.next_sequence_number_, lease);
    }
    static bool PublishLate(Database& db, uint64_t sequence, Slice key) {
        std::unique_lock<std::shared_mutex> lock(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load();
        if (!set) return false;
        const auto* bytes = reinterpret_cast<const uint8_t*>(key.data());
        auto* table = MemtableSet::KeyShardEnabled()
            ? set->MemtableForHash(MemSpanHash{}({bytes, static_cast<uint32_t>(key.size())}))
            : set->GetMemtables().front();
        const uint8_t value = 7;
        return table->Put(bytes, key.size(), &value, 1, sequence) == Memtable::PutResult::kInserted;
    }
    static bool HasRangeOnlyRun(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& [id, md] : db.bucket_metadata_) {
            (void)id;
            if (md->range_tombstones && md->sstable_ids.empty()) return true;
        }
        return false;
    }
    static bool WithinBudget(Database& db) {
        const auto budget = db.memtable_budget_->GetSnapshot();
        return budget.peak_reserved_bytes <= budget.memtable_limit_bytes &&
            budget.reserved_bytes + budget.cache_reserved_bytes <= budget.memtable_limit_bytes;
    }
};
} // namespace axiom

namespace {
using Bytes = std::vector<uint8_t>;
using Model = std::map<Bytes, Bytes>;
using namespace std::chrono_literals;
void Require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
axiom::Slice Slice(const Bytes& bytes) { return {bytes.data(), bytes.size()}; }
Bytes Key(unsigned n) {
    if (n == 0) return {};
    Bytes key{static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
    if (n == 42) key.resize(4099, 0x80);
    return key;
}
void Erase(Model& model, const Bytes& begin, const Bytes& end) {
    model.erase(model.lower_bound(begin), model.lower_bound(end));
}
void Put(axiom::Database& db, const Bytes& key, const Bytes& value) {
    Check(db.Put({}, Slice(key), Slice(value)));
}
void Verify(axiom::Database& db, const Model& model) {
    for (unsigned n = 0; n < 96; ++n) {
        const auto key = Key(n);
        Bytes actual{0xff};
        std::error_code error;
        const bool found = db.Get(key.data(), key.size(), actual, error);
        const auto expected = model.find(key);
        Require(!error && found == (expected != model.end()) &&
                    (!found || actual == expected->second), "range Get differs from model");
    }
    for (const unsigned start : {0u, 17u, 90u}) {
        const auto key = Key(start);
        for (const size_t limit : {size_t{1}, size_t{7}, size_t{100}}) {
            std::vector<axiom::Database::ScanRecord> rows;
            std::error_code error;
            Require(db.Scan(key.data(), key.size(), limit, rows, error) && !error,
                    "range Scan failed");
            auto expected = model.lower_bound(key);
            size_t i = 0;
            while (i < limit && expected != model.end()) {
                Require(i < rows.size() && rows[i].key == expected->first &&
                            rows[i].value == expected->second, "range Scan differs from model");
                ++i;
                ++expected;
            }
            Require(rows.size() == i, "range Scan returned extra rows");
        }
    }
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
    c.k_l0 = 4;
    c.k_general = 4;
    c.l0_max_generations = 4;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0;
    c.coalesced_l0_flush = mode == "--coalesced";
    c.fused_l0_promotion = mode == "--fused";
    return c;
}
void ModelAndReopen(const axiom::DatabaseConfig& config) {
    Model model;
    {
        axiom::Database db(config);
        for (unsigned n = 0; n < 96; ++n) {
            model[Key(n)] = Bytes(n % 5, static_cast<uint8_t>(n));
            Put(db, Key(n), model[Key(n)]);
        }
        db.ForceFlush();
        // The newer marker has no hash routes or point pages of its own.
        Check(db.DeleteRange(Slice(Key(0)), Slice(Key(31))));
        Erase(model, Key(0), Key(31));
        db.ForceFlush();
        Require(axiom::DatabaseRangeDeleteTestPeer::HasRangeOnlyRun(db),
                "range-only run was discarded or unnecessarily has SSTs");
        Verify(db, model);
    }
    {
        axiom::Database db(config);
        Verify(db, model);
        axiom::WriteBatch batch;
        Check(batch.DeleteRange(Slice(Key(30)), Slice(Key(80))));
        Erase(model, Key(30), Key(80));
        Check(batch.Put(Slice(Key(30)), "later begin"));
        model[Key(30)] = Bytes{'l','a','t','e','r',' ','b','e','g','i','n'};
        // A shorter same-begin marker must not replace the older tail.
        Check(batch.DeleteRange(Slice(Key(31)), Slice(Key(95))));
        Erase(model, Key(31), Key(95));
        Check(batch.DeleteRange(Slice(Key(31)), Slice(Key(32))));
        Check(batch.Put(Slice(Key(31)), ""));
        model[Key(31)] = {};
        Check(batch.Put(Slice(Key(50)), "discarded"));
        Check(batch.DeleteRange(Slice(Key(45)), Slice(Key(51))));
        Check(db.Write(batch));
        Verify(db, model);
        Require(db.DeleteRange("z", "a").IsInvalidArgument() &&
                db.DeleteRange("a", "a").IsInvalidArgument(), "invalid range accepted");
        Require(db.DeleteRange(axiom::WriteOptions{false, true}, "a", "z").IsInvalidArgument(),
                "sync range without WAL accepted");
        // A private allocation refusal cannot publish the valid Put prefix.
        batch.Clear();
        Check(batch.Put(Slice(Key(2)), "must not publish"));
        for (unsigned n = 0; n < 16000; ++n) Check(batch.DeleteRange("a", "b"));
        Require(db.Write(batch).IsInvalidArgument(), "oversized range image accepted");
        Verify(db, model);

        std::mt19937 random(7163);
        for (unsigned round = 0; round < 32; ++round) {
            batch.Clear();
            for (unsigned i = 0; i < 16; ++i) {
                const unsigned id = random() % 96;
                const Bytes key = Key(id);
                switch (random() % 3) {
                case 0: {
                    const Bytes end = Key(id + 1 + random() % (96 - id));
                    Check(batch.DeleteRange(Slice(key), Slice(end)));
                    Erase(model, key, end);
                    break;
                }
                case 1:
                    Check(batch.Delete(Slice(key)));
                    model.erase(key);
                    break;
                default: {
                    Bytes value(random() % 40, static_cast<uint8_t>(round));
                    Check(batch.Put(Slice(key), Slice(value)));
                    model[key] = std::move(value);
                }
                }
            }
            Check(db.Write(batch));
            if (round % 4 == 3) db.ForceFlush();
            Verify(db, model);
            Require(axiom::DatabaseRangeDeleteTestPeer::WithinBudget(db), "range pipeline budget exceeded");
        }
        Check(db.DeleteRange(Slice(Key(0)), Slice(Key(96))));
        model.clear();
        db.ForceFlush();
        Verify(db, model);
    }
    {
        axiom::Database db(config);
        Verify(db, model);
        Put(db, {}, {});
        model[{}] = {};
        Put(db, Key(50), Bytes{0, 0x80, 0xff});
        model[Key(50)] = Bytes{0, 0x80, 0xff};
        db.ForceFlush();
    }
    { axiom::Database db(config); Verify(db, model); }
}

void DelayedWriterAndConcurrency(const axiom::DatabaseConfig& config) {
    using Peer = axiom::DatabaseRangeDeleteTestPeer;
    axiom::Database db(config);
    Check(db.Put({}, "a", "old"));
    Check(db.Put({}, "b", "old"));
    axiom::WriteSequenceDomain::Lease lease;
    auto older = Peer::Reserve(db, lease);
    auto deletion = std::async(std::launch::async, [&] { return db.DeleteRange("a", "c"); });
    const bool independent = deletion.wait_for(5s) == std::future_status::ready;
    if (!independent) older.Complete();
    Check(deletion.get());
    Require(independent, "range publication waited for an older writer");
    db.ForceFlush();
    Check(db.Put({}, "z", "outside")); // Allocate a fresh active set.
    Require(Peer::PublishLate(db, older.first(), "a"), "late writer fixture failed");
    older.Complete();
    Bytes actual;
    std::error_code error;
    Require(!db.Get(reinterpret_cast<const uint8_t*>("a"), 1, actual, error) && !error,
            "late older writer resurrected a covered key");
    db.ForceFlush();
    axiom::WriteBatch batch;
    const auto pair = [&](unsigned version) {
        batch.Clear();
        Check(batch.DeleteRange("a", "c"));
        Check(batch.Put("a", std::to_string(version)));
        Check(batch.Put("b", std::to_string(version)));
        Check(db.Write(batch));
    };
    pair(0);
    std::atomic<bool> stop{false}, failed{false};
    std::atomic<uint64_t> reads{0};
    std::thread reader([&] {
        try {
            while (!stop.load(std::memory_order_acquire)) {
                std::vector<axiom::Database::ScanRecord> rows;
                std::error_code ec;
                const uint8_t a = 'a';
                if (!db.Scan(&a, 1, 2, rows, ec) || ec || rows.size() != 2 ||
                    rows[0].key != Bytes{'a'} || rows[1].key != Bytes{'b'} ||
                    rows[0].value != rows[1].value) failed.store(true);
                Bytes value;
                if (!db.Get(&a, 1, value, ec) || ec) failed.store(true);
                ++reads;
            }
        } catch (...) { failed.store(true); }
    });
    try {
        for (unsigned version = 1; version <= 32; ++version) {
            pair(version);
            if (version % 4 == 0) db.ForceFlush();
        }
    } catch (...) {
        stop.store(true, std::memory_order_release);
        reader.join();
        throw;
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    Require(reads.load() && !failed.load(), "read observed a partial range/Put batch");
}

void MissingSidecar(const axiom::DatabaseConfig& config, bool corrupt) {
    {
        axiom::Database db(config);
        Check(db.Put({}, "a", "old"));
        db.ForceFlush();
        Check(db.DeleteRange("a", "z"));
        db.ForceFlush();
    }
    std::filesystem::path sidecar;
    for (const auto& entry : std::filesystem::directory_iterator(config.data_directory))
        if (entry.path().filename().string().find(".rdel-") != std::string::npos)
            sidecar = entry.path();
    Require(!sidecar.empty(), "missing recovery fixture sidecar");
    if (corrupt) {
        std::fstream stream(sidecar, std::ios::in | std::ios::out | std::ios::binary);
        stream.put('!');
        Require(static_cast<bool>(stream), "sidecar corruption fixture failed");
    } else {
        std::filesystem::rename(sidecar, sidecar.string() + ".removed-for-test");
    }
    bool rejected = false;
    try { axiom::Database db(config); }
    catch (const std::system_error&) { rejected = true; }
    Require(rejected, "reopen silently omitted committed range coverage");
}

void MarkerOnlyCohorts(const std::string& path) {
    // Regression from the separately qualified workload: range-only L0 runs
    // acquire an empty SST when merged. Further compaction must recognize that
    // valid empty image and never demand point-route provenance for it.
    for (const char* name : {"AXIOM_ROUTE_STREAMING", "AXIOM_PRETERMINAL_FOLD",
            "AXIOM_ROLLING_OVERSIZED_FOLD", "AXIOM_EXACT_COHORT_CARRY",
            "AXIOM_PACE_COALESCE", "AXIOM_PACE_COMPENSATE", "AXIOM_ROUTE_INNER_PARALLEL"})
        setenv(name, "1", 1);
    auto c = Config(path, "");
    c.num_memtables = 1;
    c.max_memtable_size = 4u << 20;
    c.memtable_expected_entry_bytes = 32;
    c.num_flush_threads = 2;
    c.num_compaction_threads = 2;
    c.merge_partitions = 4;
    c.k_l0 = 8;
    c.trlmap_bit_space_power = 16;
    c.trlmap_governor_fpr = 0.01;
    const auto key = [](unsigned n) { Bytes result(16, 0); result.back() = n; return result; };
    {
        axiom::Database db(c);
        for (unsigned n = 0; n < 101; ++n) Put(db, key(n), Bytes(8, 17));
        db.ForceFlush();
    }
    {
        axiom::Database db(c);
        for (unsigned n = 0; n < 101; ++n)
            Check(db.DeleteRange(Slice(key(n)), Slice(key(n + 1))));
        db.ForceFlush();
    }
    {
        axiom::Database db(c);
        for (unsigned n = 0; n < 101; ++n) {
            const Bytes k = key(n);
            Bytes value;
            std::error_code error;
            Require(!db.Get(k.data(), k.size(), value, error) && !error,
                    "marker-only compaction lost deletion coverage");
        }
        std::vector<axiom::Database::ScanRecord> rows;
        std::error_code error;
        Require(db.Scan(nullptr, 0, 102, rows, error) && !error && rows.empty(),
                "marker-only compaction retained visible keys");
    }
}
} // namespace

int main(int argc, char** argv) {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-range-delete-" + std::to_string(getpid()));
    try {
        const std::string mode = argc == 2 ? argv[1] : "";
        if (mode == "--marker-only") {
            std::filesystem::create_directory(root);
            MarkerOnlyCohorts((root / "empty-cohorts").string());
            std::cout << "PASS marker-only cohorts across promotion, deepening and reopen\n";
            return 0;
        }
        Require(argc <= 2 && (mode.empty() || mode == "--coalesced" || mode == "--fused"),
                "unknown test mode");
        std::filesystem::create_directory(root);
        ModelAndReopen(Config((root / "model").string(), mode));
        DelayedWriterAndConcurrency(Config((root / "concurrent").string(), mode));
        MissingSidecar(Config((root / "missing").string(), mode), false);
        MissingSidecar(Config((root / "corrupt").string(), mode), true);
        auto wal = Config((root / "wal").string(), mode);
        wal.disable_wal = false;
        {
            axiom::Database db(wal);
            Put(db, Bytes{'a'}, Bytes{1});
            Put(db, Bytes{'m'}, Bytes{2});
            Put(db, Bytes{'z'}, Bytes{3});
            Check(db.DeleteRange(axiom::WriteOptions{false, true}, "a", "z"));
        }
        {
            axiom::Database db(wal);
            Bytes value;
            std::error_code error;
            for (uint8_t key : {'a', 'm'})
                Require(!db.Get(&key, 1, value, error) && !error,
                        "synchronous WAL range resurrected a deleted key");
            const uint8_t end = 'z';
            Require(db.Get(&end, 1, value, error) && !error && value == Bytes{3},
                    "synchronous WAL range deleted its exclusive endpoint");
        }
        std::cout << "PASS range model, batch order, independent publication, reads and recovery\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
