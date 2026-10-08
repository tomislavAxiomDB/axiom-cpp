#include "database.h"

#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
struct DatabaseSnapshotTestPeer {
    struct HeldOrderBuilds {
        std::promise<void> release;
        std::future<void> worker;
        explicit HeldOrderBuilds(Database& db) {
            std::promise<void> ready;
            auto started = ready.get_future();
            worker = std::async(std::launch::async,
                [&db, ready = std::move(ready), released = release.get_future()]() mutable {
                    std::shared_lock<std::shared_mutex> owner(db.active_set_mutex_);
                    std::vector<std::unique_lock<std::mutex>> builders;
                    for (auto* table : db.active_memtable_set_.load()->GetMemtables())
                        builders.emplace_back(table->order_build_mutex_);
                    ready.set_value();
                    released.wait();
                });
            started.get();
        }
        ~HeldOrderBuilds() { release.set_value(); worker.wait(); }
    };
};
}

namespace {
using Model = std::map<std::string, std::string>;
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }

void Check(axiom::Database& db, axiom::ReadOptions read, const Model& expected) {
    const std::string lower = "m/", upper = "n/";
    read.iterate_lower_bound = lower;
    read.iterate_upper_bound = upper;
    axiom::Database::ScanBuffer rows;
    Ok(db.Scan(read, {}, SIZE_MAX, &rows));
    Require(rows.entries.size() == expected.size(), "bounded scan count changed");
    size_t i = 0;
    for (const auto& [key, value] : expected) {
        Require(axiom::Slice(rows.Key(i), rows.entries[i].key_len).ToString() == key &&
                axiom::Slice(rows.Value(i), rows.entries[i].value_len).ToString() == value,
                "bounded scan changed a visible version");
        ++i;
    }
    auto iterator = db.NewIterator(read);
    iterator->SeekToFirst();
    for (const auto& [key, value] : expected) {
        Require(iterator->Valid() && iterator->key().ToString() == key &&
                iterator->value().ToString() == value, "forward bounded iterator mismatch");
        iterator->Next();
    }
    Require(!iterator->Valid(), "forward iterator escaped upper bound"); Ok(iterator->status());
    iterator->SeekToLast();
    for (auto row = expected.rbegin(); row != expected.rend(); ++row) {
        Require(iterator->Valid() && iterator->key().ToString() == row->first &&
                iterator->value().ToString() == row->second, "reverse bounded iterator mismatch");
        iterator->Prev();
    }
    Require(!iterator->Valid(), "reverse iterator escaped lower bound"); Ok(iterator->status());
}

void Run(const std::string& path) {
    axiom::DatabaseConfig config;
    config.data_directory = path;
    config.disable_wal = true;
    config.size_tiered = true;
    config.rolling_bottom = true;
    config.num_memtables = 2;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 4u << 20;
    config.memtable_pipeline_budget_bytes = 32u << 20;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 2;
    config.merge_partitions = 2;
    config.k_l0 = 2;
    config.k_general = 2;
    config.chunk_num_pages = 1;
    config.trlmap_bit_space_power = 12;
    config.malloc_trim_interval_ms = 0;
    axiom::Database db(config);
    for (size_t i = 0; i < 2 * axiom::Memtable::kOrderBlockRecords; ++i) {
        Ok(db.Put({}, "a/" + std::to_string(i), "outside-low"));
        Ok(db.Put({}, "z/" + std::to_string(i), "outside-high"));
    }
    const Model original{{"m/a", "original"}, {"m/b", ""}, {"m/c", "last"}};
    for (const auto& [key, value] : original) Ok(db.Put({}, key, value));
    axiom::ReadOptions old;
    old.snapshot = db.GetSnapshot();
    // More duplicate physical records than one existing scan slab can hold:
    // deleted versions must consume and refill the bounded tail safely.
    for (size_t i = 0; i < 3 * axiom::Memtable::kOrderBlockRecords; ++i)
        Ok(db.Put({}, "m/a", std::to_string(i)));
    Ok(db.Delete({}, "m/a"));
    const Model latest{{"m/b", ""}, {"m/c", "last"}};
    {
        // Exercise the fallback deterministically while another builder owns
        // every shard. No scan may wait for it or build a private full index.
        axiom::DatabaseSnapshotTestPeer::HeldOrderBuilds held(db);
        axiom::ReadOptions empty;
        empty.iterate_lower_bound = "q/";
        empty.iterate_upper_bound = "r/";
        const auto before = db.GetScanStats();
        axiom::Database::ScanBuffer rows;
        Ok(db.Scan(empty, {}, SIZE_MAX, &rows));
        auto iterator = db.NewIterator(empty);
        iterator->SeekToLast();
        Require(!iterator->Valid() && iterator->status().ok() && rows.entries.empty(),
                "empty bounded interval returned a record");
        const auto after = db.GetScanStats();
        Require(after.memtable_tail_records > before.memtable_tail_records &&
                after.memtable_index_builds == before.memtable_index_builds,
                "fixture did not exercise an unindexed tail");
        Require(after.memtable_tail_candidates == before.memtable_tail_candidates,
                "out-of-range records reached a bounded tail heap");
        Check(db, {}, latest);
        Check(db, old, original);
    }
    Check(db, {}, latest); // ordered-index path agrees with the fallback
    Check(db, old, original);
    old.snapshot = {};
    db.ForceFlush();
    Check(db, {}, latest);
    db.Shutdown();
}
}

int main() {
    const auto path = (std::filesystem::temp_directory_path() /
        ("axiom-scan-bounds-" + std::to_string(getpid()))).string();
    try {
        std::filesystem::create_directories(path);
        // The public default layout must also accept a fresh directory with
        // no layout.meta, while the bounded-tail model uses graded tiers.
        {
            axiom::DatabaseConfig fresh;
            fresh.data_directory = path;
            fresh.disable_wal = true;
            fresh.num_memtables = 2;
            fresh.adaptive_memtable_shards = false;
            fresh.max_memtable_size = 256u << 10;
            fresh.memtable_pipeline_budget_bytes = 8u << 20;
            fresh.num_flush_threads = 2;
            fresh.num_flush_sort_threads = 2;
            fresh.num_compaction_threads = 2;
            fresh.trlmap_bit_space_power = 12;
            fresh.malloc_trim_interval_ms = 0;
            axiom::Database db(fresh);
            db.Shutdown();
        }
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        Run(path);
        std::filesystem::remove_all(path);
        std::cout << "bounded memtable selection, refills and snapshot models passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(path);
        return 1;
    }
}
