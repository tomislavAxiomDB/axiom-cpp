#include "database.h"
#include "axiom/write_batch.h"

#include <atomic>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {
using Model = std::map<std::string, std::string>;
void Require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::DatabaseConfig Config(const std::string& directory) {
    axiom::DatabaseConfig c;
    c.data_directory = directory;
    c.disable_wal = true;
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.num_memtables = 2;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.num_flush_threads = 2;
    c.num_flush_sort_threads = 2;
    c.num_compaction_threads = 2;
    c.merge_partitions = 4;
    c.chunk_num_pages = 1;
    c.k_l0 = 2;
    c.k_general = 2;
    c.l0_max_generations = 4;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.delayed_write_bytes_per_sec = 0;
    c.malloc_trim_interval_ms = 0;
    return c;
}
std::string Key(size_t n) {
    if (n == 0) return {};
    if (n == 31) return std::string(5000, 'z');
    return "key" + std::to_string(100 + n);
}
void Check(axiom::Database& db, const axiom::ReadOptions& options, const Model& expected) {
    std::vector<std::string> owned;
    for (size_t i = 0; i < 32; ++i) owned.push_back(Key(i));
    owned.push_back("absent");
    owned.push_back(Key(5));
    std::vector<axiom::Slice> keys;
    for (const auto& key : owned) keys.push_back(key);
    std::vector<std::vector<uint8_t>> batched(keys.size());
    std::vector<axiom::Status> statuses(keys.size());
    Ok(db.MultiGet(options, keys.data(), keys.size(), batched.data(), statuses.data()));
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto found = expected.find(owned[i]);
        Require(statuses[i].ok() == (found != expected.end()) &&
                (statuses[i].ok() || statuses[i].IsNotFound()),
                "MultiGet presence mismatch " + statuses[i].ToString());
        Require(found == expected.end() ? batched[i].empty() :
                std::string(batched[i].begin(), batched[i].end()) == found->second,
                "MultiGet returned a different snapshot version");
    }
    for (size_t n = 0; n < 32; ++n) {
        const auto key = Key(n);
        const auto found = expected.find(key);
        std::vector<uint8_t> value{255};
        uint64_t sequence = 0;
        const auto status = db.GetWithSeq(options, key, &value, &sequence);
        Require(status.ok() == (found != expected.end()) && (status.ok() || status.IsNotFound()),
                "snapshot presence mismatch key=" + std::to_string(n) + " " + status.ToString());
        Require(found == expected.end() ? value.empty() :
            std::string(value.begin(), value.end()) == found->second,
            "snapshot value changed key=" + std::to_string(n));
        if (options.snapshot && sequence != axiom::Database::kNoRecordSequence)
            Require(sequence < options.snapshot.read_before(), "snapshot saw a later sequence");
    }
    const auto check_scan = [&](axiom::ReadOptions read, const std::string& start, size_t limit) {
        axiom::Database::ScanBuffer result;
        Ok(db.Scan(read, start, limit, &result));
        auto first = expected.lower_bound(start);
        if (read.iterate_lower_bound)
            first = expected.lower_bound(std::max(start, read.iterate_lower_bound->ToString()));
        size_t row = 0;
        while (first != expected.end() && row < limit) {
            if (read.iterate_upper_bound && first->first >= read.iterate_upper_bound->ToString()) break;
            if (read.prefix_same_as_start && first->first.compare(0, start.size(), start) != 0) break;
            Require(row < result.entries.size() &&
                std::string(reinterpret_cast<const char*>(result.Key(row)), result.entries[row].key_len) == first->first &&
                std::string(reinterpret_cast<const char*>(result.Value(row)), result.entries[row].value_len) == first->second,
                "snapshot scan lost, resurrected or changed a version");
            ++first;
            ++row;
        }
        Require(row == result.entries.size(), "snapshot scan ignored its limit, bounds or prefix");
    };
    check_scan(options, "", 64);
    check_scan(options, "key108", 3);
    auto bounded = options;
    bounded.iterate_lower_bound = "key105";
    bounded.iterate_upper_bound = "key116";
    check_scan(bounded, "", 64);
    bounded.prefix_same_as_start = true;
    check_scan(bounded, "key11", 64);
}
uint64_t SnapshotCount(axiom::Database& db) {
    uint64_t count;
    Require(db.GetIntProperty("axiom.num-snapshots", &count), "snapshot property missing");
    return count;
}
void Walk(axiom::Iterator& iterator, const Model& model) {
    iterator.SeekToFirst();
    for (const auto& [key, value] : model) {
        Require(iterator.Valid() && iterator.key().ToString() == key &&
                iterator.value().ToString() == value, "forward iterator model mismatch " + iterator.status().ToString());
        iterator.Next();
    }
    Require(!iterator.Valid() && iterator.status().ok(), "forward iterator end mismatch");
    iterator.SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        Require(iterator.Valid() && iterator.key().ToString() == it->first &&
                iterator.value().ToString() == it->second, "reverse iterator model mismatch " + iterator.status().ToString());
        iterator.Prev();
    }
    Require(!iterator.Valid() && iterator.status().ok(), "reverse iterator end mismatch");
    for (auto it = model.begin(); it != model.end(); ++it) {
        iterator.Seek(it->first);
        Require(iterator.Valid() && iterator.value().ToString() == it->second, "iterator Seek mismatch");
        iterator.SeekForPrev(it->first);
        Require(iterator.Valid() && iterator.key().ToString() == it->first &&
                iterator.value().ToString() == it->second, "iterator SeekForPrev mismatch");
        if (it != model.begin()) {
            iterator.Prev();
            Require(iterator.Valid() && iterator.key().ToString() == std::prev(it)->first,
                    "iterator reverse step mismatch");
            iterator.Next();
            Require(iterator.Valid() && iterator.key().ToString() == it->first,
                    "iterator direction change mismatch");
        }
    }
}
void IteratorOptions(axiom::Database& db, const axiom::ReadOptions& options, const Model& expected) {
    auto iterator = db.NewIterator(options);
    Walk(*iterator, expected);
    auto read = options;
    std::string lower = "key105", upper = "key116";
    read.iterate_lower_bound = lower;
    read.iterate_upper_bound = upper;
    auto bounded = db.NewIterator(read);
    Model subset(expected.lower_bound(lower), expected.lower_bound(upper));
    lower.assign("changed"); upper.clear();
    Walk(*bounded, subset); // Bounds were copied, including across direction changes.
    read = options;
    read.prefix_same_as_start = true;
    auto prefix = db.NewIterator(read);
    prefix->Seek("key11");
    for (auto it = expected.lower_bound("key11"); it != expected.end() &&
         it->first.compare(0, 5, "key11") == 0; ++it) {
        Require(prefix->Valid() && prefix->key().ToString() == it->first, "iterator prefix mismatch");
        prefix->Next();
    }
    Require(!prefix->Valid() && prefix->status().ok(), "iterator prefix escaped its interval");
}
void ModelAndLifetime(const std::string& directory, bool aligned) {
    auto config = Config(directory);
    config.align_small_records = aligned;
    Model latest;
    axiom::Snapshot surviving_close;
    {
        axiom::Database db(config);
        std::vector<std::pair<axiom::ReadOptions, Model>> views;
        std::unique_ptr<axiom::Iterator> idle;
        Model idle_model;
        views.push_back({{db.GetSnapshot()}, {}});
        Require(SnapshotCount(db) == 1, "empty snapshot was not registered");
        for (size_t generation = 0; generation < 32; ++generation) {
            for (size_t n = 0; n < 32; ++n) {
                const auto key = Key(n);
                if ((n + generation) % 7 == 0) {
                    Ok(db.Delete({}, key));
                    latest.erase(key);
                } else {
                    const std::string value(n % 11 == 0 ? 0 : 1000 + (generation % 3) * 3048,
                                            static_cast<char>(generation + n));
                    Ok(db.Put({}, key, value));
                    latest[key] = value;
                }
            }
            if (generation % 4 == 1) {
                const auto begin = Key(4), end = Key(20);
                Ok(db.DeleteRange(begin, end));
                latest.erase(latest.lower_bound(begin), latest.lower_bound(end));
            }
            if (generation == 0 || generation == 7 || generation == 15)
                views.push_back({{db.GetSnapshot()}, latest});
            if (generation == 0) {
                idle = db.NewIterator(views.back().first);
                idle->SeekToFirst();
                idle_model = latest;
            }
            for (const auto& [options, model] : views) Check(db, options, model);
            Check(db, {}, latest);
            db.ForceFlush();
            for (const auto& [options, model] : views) Check(db, options, model);
            if (generation == 15 || generation == 31) {
                for (const auto& [options, model] : views) IteratorOptions(db, options, model);
                IteratorOptions(db, {}, latest);
            }
        }
        Walk(*idle, idle_model); // All flushes/compactions completed while this reader was idle.
        idle.reset();
        Require(SnapshotCount(db) == views.size(), "snapshot copies duplicated registrations");
        auto copy = views.back().first.snapshot;
        db.ReleaseSnapshot(copy);
        Require(!copy && SnapshotCount(db) == views.size(), "copy release unregistered a live reader");
        axiom::Database other(Config(directory + "-other"));
        std::vector<uint8_t> value;
        Require(other.Get(views.back().first, "key101", &value).IsInvalidArgument(),
                "foreign snapshot was accepted");
        auto foreign = other.NewIterator(views.back().first);
        foreign->SeekToFirst();
        Require(!foreign->Valid() && foreign->status().IsInvalidArgument(), "foreign iterator was accepted");
        foreign.reset();
        views.clear();
        Require(SnapshotCount(db) == 0, "released snapshot registrations leaked");
        surviving_close = db.GetSnapshot();
        db.Shutdown();
    }
    // A handle owns registration storage independently of Database lifetime.
    std::thread release([snapshot = std::move(surviving_close)]() mutable { snapshot = {}; });
    release.join();
    axiom::Database reopened(config);
    Check(reopened, {}, latest);
}

void BatchWaveAndBinaryBounds(const std::string& directory) {
    axiom::Database db(Config(directory));
    Model model;
    for (const auto& key : std::vector<std::string>{"", std::string(1, '\0'), std::string(2, '\0'),
         "a", std::string("a\0", 2), std::string("a\xff", 2), "b", std::string(1, '\xff')}) {
        const std::string value = key + "value";
        Ok(db.Put({}, key, value)); model[key] = value;
    }
    auto iterator = db.NewIterator();
    Walk(*iterator, model);
    db.ForceFlush();
    Walk(*iterator, model);
    iterator->SeekForPrev("az");
    Require(iterator->Valid() && iterator->key().ToString() == std::string("a\0", 2), "reverse gap seek mismatch");
    iterator->Seek("az");
    Require(iterator->Valid() && iterator->key().ToString() == std::string("a\xff", 2), "forward gap seek mismatch");
    std::array<axiom::Slice, 64> keys;
    std::array<std::vector<uint8_t>, 64> values;
    std::array<axiom::Status, 64> statuses;
    for (size_t i = 0; i < keys.size(); ++i) keys[i] = i % 2 ? "a" : "b";
    const auto before = db.GetScanStats();
    const auto reads = db.GetReadStats();
    Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(db.GetScanStats().waves - before.waves == 1 &&
            db.GetReadStats().page_reads - reads.page_reads == 1,
            "MultiGet did not coalesce duplicate page requests into one I/O wave");
    for (size_t i = 0; i < keys.size(); ++i)
        Require(statuses[i].ok() && std::string(values[i].begin(), values[i].end()) == model.at(keys[i].ToString()),
                "coalesced MultiGet result mismatch");
    keys[0] = axiom::Slice(nullptr, 1);
    Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].IsInvalidArgument() && values[0].empty() && statuses[1].ok(),
            "MultiGet per-key argument isolation failed");
}
void ReverseVisibilityWork(const std::string& directory, bool mixed) {
    auto config = Config(directory);
    config.k_l0 = 8; config.k_general = 8;
    config.max_memtable_size = 2u << 20;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    axiom::Database db(config);
    Ok(db.Put({}, "x", "visible")); db.ForceFlush();
    if (mixed) Ok(db.Put({}, "a", "older"));
    const axiom::ReadOptions read{db.GetSnapshot()};
    for (size_t i = 0; i < 4096; ++i) {
        const auto key = "b" + std::to_string(10000 + i);
        Ok(db.Put({}, key, std::string(128, 'n')));
    }
    db.ForceFlush();
    auto iterator = db.NewIterator(read);
    const auto before = db.GetReadStats().page_reads;
    iterator->SeekForPrev("y");
    const auto pages = db.GetReadStats().page_reads - before;
    Require(iterator->Valid() && iterator->key().ToString() == "x" &&
            iterator->value().ToString() == "visible", "reverse visibility predecessor mismatch");
    Require(pages <= 8, "reverse seek drained invisible source keys: pages=" + std::to_string(pages));
    std::cout << "PASS reverse visibility mixed=" << mixed << " pages=" << pages << '\n';
}
void RangeSeekWork(const std::string& directory, bool flushed_range) {
    auto config = Config(directory);
    config.k_l0 = 8; config.k_general = 8;
    config.max_memtable_size = 2u << 20;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    axiom::Database db(config);
    Ok(db.Put({}, "a", "left"));
    for (size_t i = 0; i < 4096; ++i)
        Ok(db.Put({}, "r" + std::to_string(100000 + i), std::string(128, 'o')));
    Ok(db.Put({}, "z", "right"));
    db.ForceFlush();
    const axiom::ReadOptions old{db.GetSnapshot()};
    Ok(db.DeleteRange("r100000", "r104096"));
    if (flushed_range) db.ForceFlush();
    Ok(db.Put({}, "r102050", "newer"));
    auto iterator = db.NewIterator({});
    const auto before = db.GetScanStats();
    const auto bounded_work = [&](const auto& first, const auto& last) {
        const auto decoded = last.pages_decoded - first.pages_decoded;
        Require(decoded > 0 && decoded <= 32,
                "range seek decoded the deleted interval or omitted accounting: pages=" + std::to_string(decoded));
        Require(last.pages_read - first.pages_read <= 32, "range seek read the deleted interval");
    };
    iterator->Seek("r101000");
    Require(iterator->Valid() && iterator->key().ToString() == "r102050" &&
            iterator->value().ToString() == "newer", "range seek skipped a newer point");
    iterator->Next();
    Require(iterator->Valid() && iterator->key().ToString() == "z", "range seek lost right boundary");
    const auto forward = db.GetScanStats();
    bounded_work(before, forward);
    iterator->SeekForPrev("r103000");
    Require(iterator->Valid() && iterator->key().ToString() == "r102050", "reverse range seek skipped newer point");
    iterator->Prev();
    Require(iterator->Valid() && iterator->key().ToString() == "a", "reverse range seek lost left boundary");
    Require(iterator->status().ok(), "range seek read error");
    const auto after = db.GetScanStats();
    bounded_work(forward, after);
    auto historical = db.NewIterator(old);
    historical->Seek("r101000");
    Require(historical->Valid() && historical->key().ToString() == "r101000" &&
            historical->value().ToString() == std::string(128, 'o'), "range jump erased snapshot history");
    historical->SeekForPrev("r103000");
    Require(historical->Valid() && historical->key().ToString() == "r103000", "reverse range jump erased snapshot history");
    std::cout << "PASS range seek flushed=" << flushed_range
              << " decoded=" << after.pages_decoded - before.pages_decoded << '\n';
}
void AtomicBatches(const std::string& directory) {
    axiom::Database db(Config(directory));
    std::atomic<bool> failed{false};
    std::thread batches([&] {
        for (size_t i = 0; i < 128; ++i) {
            axiom::WriteBatch batch;
            const auto value = std::to_string(i);
            if (i % 7 == 0) {
                if (!batch.Delete("pair/a").ok() || !batch.Delete("pair/b").ok()) failed = true;
            } else if (!batch.Put("pair/a", value).ok() || !batch.Put("pair/b", value).ok()) failed = true;
            if (!db.Write(batch).ok()) failed = true;
        }
    });
    std::thread points([&] {
        for (size_t i = 0; i < 4096; ++i)
            if (!db.Put({}, "noise", std::to_string(i)).ok()) failed = true;
    });
    std::exception_ptr read_error;
    try {
        for (size_t i = 0; i < 128; ++i) {
            const axiom::ReadOptions read{db.GetSnapshot()};
            std::vector<uint8_t> a, b;
            const auto sa = db.Get(read, "pair/a", &a), sb = db.Get(read, "pair/b", &b);
            if (!(sa.ok() || sa.IsNotFound()) || sa.code() != sb.code() || a != b) failed = true;
            std::array<axiom::Slice, 128> keys;
            std::array<std::vector<uint8_t>, 128> values;
            std::array<axiom::Status, 128> statuses;
            for (size_t k = 0; k < keys.size(); ++k) keys[k] = k % 2 ? "pair/a" : "pair/b";
            Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
            for (size_t k = 0; k < keys.size(); ++k)
                if (!(statuses[k].ok() || statuses[k].IsNotFound()) ||
                    statuses[k].code() != statuses[0].code() || values[k] != values[0]) failed = true;
        }
    } catch (...) { read_error = std::current_exception(); }
    batches.join();
    points.join();
    if (read_error) std::rethrow_exception(read_error);
    Require(!failed, "snapshot observed part of a batch or failed under concurrent writes");
    db.ForceFlush();
    Require(SnapshotCount(db) == 0, "concurrent reader registration leaked");
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-database-snapshots-" + std::to_string(getpid()));
    try {
        ModelAndLifetime((root / "unaligned").string(), false);
        ModelAndLifetime((root / "aligned").string(), true);
        BatchWaveAndBinaryBounds((root / "batch-wave").string());
        ReverseVisibilityWork((root / "reverse-newer").string(), false);
        ReverseVisibilityWork((root / "reverse-mixed").string(), true);
        RangeSeekWork((root / "range-memory").string(), false);
        RangeSeekWork((root / "range-disk").string(), true);
        AtomicBatches((root / "batches").string());
        std::cout << "PASS snapshot model through memory, flush, compaction, deletes and lifetime\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
