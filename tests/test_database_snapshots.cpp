#include "database.h"
#include "axiom/write_batch.h"
#include "uring_read.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static uint64_t BatchSequence() { return UringRead::Tl().batch_seq; }
    static bool Available() { return UringRead::Tl().ok && UringRead::BatchEnabled(); }
    static bool Submitted() { return io_uring_sq_ready(&UringRead::Tl().ring) == 0; }
};
struct DatabaseSnapshotTestPeer {
    static bool FailingPreparationDrains(Database& db) {
        std::shared_ptr<const BucketMetadata> metadata;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            for (const auto& entry : db.bucket_metadata_)
                if (!entry.second->sstable_ids.empty()) { metadata = entry.second; break; }
        }
        if (!metadata) return false;
        size_t page = 0;
        while (page < metadata->fence_pages() && !metadata->is_page_valid(page)) ++page;
        if (page == metadata->fence_pages()) return false;
        void* allocation = nullptr;
        if (::posix_memalign(&allocation, 4096, 4096) != 0) return false;
        std::unique_ptr<void, decltype(&std::free)> buffer(allocation, &std::free);
        Database::ScanPageRead read;
        read.metadata = metadata.get(); read.first_page = page;
        read.pages = 1; read.buf = static_cast<uint8_t*>(allocation);
        size_t calls = 0;
        const auto fail = +[](void* context) {
            ++*static_cast<size_t*>(context);
            throw std::runtime_error("preparation failure");
        };
        bool caught = false;
        try { db.ReadScanPages(&read, 1, fail, &calls); }
        catch (const std::runtime_error& error) { caught = std::string(error.what()) == "preparation failure"; }
        if (!caught || calls != 1 || read.result != 4096) return false;
        // A following wave must see its own completion and bytes after all
        // previous pins/requests were released despite the CPU exception.
        read.result = -1;
        db.ReadScanPages(&read, 1);
        if (read.result != 4096) return false;
        caught = false;
        try { db.ReadScanPages(nullptr, 0, fail, &calls); }
        catch (const std::runtime_error& error) { caught = std::string(error.what()) == "preparation failure"; }
        return caught && calls == 2;
    }
    struct HeldTables {
        std::shared_lock<std::shared_mutex> owner;
        std::vector<std::unique_lock<std::shared_mutex>> tables;
        explicit HeldTables(Database& db) : owner(db.active_set_mutex_) {
            if (auto* set = db.active_memtable_set_.load())
                for (auto* table : set->GetMemtables()) tables.emplace_back(table->rw_lock_);
        }
        void Release() { tables.clear(); owner.unlock(); }
    };
    static auto HoldRouting(Database& db) {
        return std::unique_lock<std::shared_mutex>(db.routed_resolver_lifetime_mutex_);
    }
    // Hold only the logical visibility fence: physical source ownership is a
    // separate dependency. This models a publisher descheduled in its handoff.
    struct HeldPublication {
        std::unique_lock<std::mutex> owner;
        WritePublicationEpoch::Publication epoch;
        explicit HeldPublication(Database& db)
            : owner(db.range_publication_mutex_), epoch(db.range_write_epoch_.Begin()) {}
        void Release() { epoch.Complete(); owner.unlock(); }
    };
    static auto BeginPublication(Database& db) { return HeldPublication(db); }
};
}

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
#if !AXIOM_MERGE_LOCALIZE_VERIFY
    // The localization verify build re-reads every MultiGet key, so its I/O
    // counts are not the call's own.
    Require(db.GetScanStats().waves - before.waves == 1 &&
            db.GetReadStats().page_reads - reads.page_reads == 1,
            "MultiGet did not coalesce duplicate page requests into one I/O wave");
#else
    (void)before; (void)reads;
#endif
    for (size_t i = 0; i < keys.size(); ++i)
        Require(statuses[i].ok() && std::string(values[i].begin(), values[i].end()) == model.at(keys[i].ToString()),
                "coalesced MultiGet result mismatch");
    keys[0] = axiom::Slice(nullptr, 1);
    Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].IsInvalidArgument() && values[0].empty() && statuses[1].ok(),
            "MultiGet per-key argument isolation failed");
    Require(axiom::DatabaseSnapshotTestPeer::FailingPreparationDrains(db),
            "scan CPU exception escaped before I/O drain or poisoned a later wave");
}
void BatchPreparationOverlap(const std::string& directory) {
    using namespace std::chrono_literals;
    axiom::Database db(Config(directory));
    std::vector<std::string> owned;
    const std::string value(1024, 'v');
    for (size_t i = 0; i < 2 * axiom::UringRead::BatchWindow() + 7; ++i) {
        owned.push_back("overlap-" + std::to_string(1000 + i));
        Ok(db.Put({}, owned.back(), value));
    }
    db.ForceFlush();
    const axiom::ReadOptions read{db.GetSnapshot()};
    std::vector<std::vector<uint8_t>> values(owned.size());
    std::vector<axiom::Status> statuses(owned.size());
    std::promise<void> preparing, release;
    auto released = release.get_future().share();
    auto reached = preparing.get_future();
    struct Context {
        const std::vector<std::string>* keys;
        std::promise<void>* preparing;
        std::shared_future<void> release;
        uint64_t initial_sequence = 0;
        size_t prepared = 0, finished = 0;
        bool native = false, submitted = false, before_finish = false;
    } context{&owned, &preparing, released};
    const axiom::Database::MultiGetSource source{&context,
        +[](void* opaque, size_t begin, size_t n, axiom::Slice* keys) {
            auto& c = *static_cast<Context*>(opaque);
            if (begin == 0) {
                c.native = axiom::UringReadTestPeer::Available();
                c.initial_sequence = axiom::UringReadTestPeer::BatchSequence();
            }
            if (++c.prepared == 2) {
                c.submitted = axiom::UringReadTestPeer::BatchSequence() > c.initial_sequence &&
                    axiom::UringReadTestPeer::Submitted();
                c.before_finish = c.finished == 0;
                c.preparing->set_value();
                c.release.wait();
            }
            for (size_t i = 0; i < n; ++i) keys[i] = (*c.keys)[begin + i];
        },
        +[](void* opaque, size_t, size_t) { ++static_cast<Context*>(opaque)->finished; }};
    const auto before = db.GetScanStats();
    auto pending = std::async(std::launch::async, [&] {
        return db.MultiGet(read, owned.size(), values.data(), statuses.data(), source);
    });
    // Always release the callback before a future's destructor can wait on it.
    const bool entered = reached.wait_for(5s) == std::future_status::ready;
    bool not_published = false, write_progress = false;
    std::exception_ptr failure;
    if (entered) {
        not_published = db.GetScanStats().waves == before.waves;
        try {
            Ok(db.Put({}, owned.back(), "newer"));
            db.ForceFlush();
            write_progress = true;
        } catch (...) { failure = std::current_exception(); }
    }
    release.set_value();
    const auto result = pending.get();
    if (failure) std::rethrow_exception(failure);
    Ok(result);
    Require(entered && context.before_finish && not_published && write_progress,
            "future preparation waited for current publication or blocked an independent writer");
    Require(!context.native || context.submitted,
            "future preparation ran before actual read submission");
    Require(context.prepared == 3 && context.finished == 3,
            "window preparation/finalization did not execute exactly once");
    for (size_t i = 0; i < owned.size(); ++i)
        Require(statuses[i].ok() && std::string(values[i].begin(), values[i].end()) == value,
                "overlap changed the retained snapshot or key storage lifetime");

    // A provider failure in the submitted wave must drain before unwinding its
    // buffers/owners. The next complete call must not inherit any completion.
    size_t calls = 0;
    struct FailContext { const std::vector<std::string>* keys; size_t* calls; } fail_context{&owned, &calls};
    const axiom::Database::MultiGetSource fail_source{&fail_context,
        +[](void* opaque, size_t begin, size_t n, axiom::Slice* keys) {
            auto& c = *static_cast<FailContext*>(opaque);
            ++*c.calls;
            if (begin != 0) throw std::runtime_error("batch preparation failure");
            for (size_t i = 0; i < n; ++i) keys[i] = (*c.keys)[begin + i];
        }};
    bool caught = false;
    try { db.MultiGet(read, owned.size(), values.data(), statuses.data(), fail_source); }
    catch (const std::runtime_error& error) { caught = std::string(error.what()) == "batch preparation failure"; }
    Require(caught && calls == 2, "batch preparation failure was lost or retried");
    std::vector<axiom::Slice> keys;
    for (const auto& key : owned) keys.emplace_back(key);
    Ok(db.MultiGet(read, keys.data(), keys.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < owned.size(); ++i)
        Require(statuses[i].ok() && std::string(values[i].begin(), values[i].end()) == value,
                "provider exception poisoned a following batch");
}
void BatchMemoryWinnersWithoutRouting(const std::string& directory) {
    using namespace std::chrono_literals;
    axiom::Database db(Config(directory));
    for (const auto* key : {"disk", "deleted", "empty", "range-a", "range-b"})
        Ok(db.Put({}, key, "disk-base"));
    db.ForceFlush();
    const axiom::ReadOptions old{db.GetSnapshot()};
    Ok(db.Put({}, "range-a", "covered-memory"));
    Ok(db.DeleteRange("range-a", "range-z"));
    // Range batches request immediate flush, so finish that publication before
    // constructing the deliberately memory-only part of the fixture.
    db.ForceFlush();
    std::vector<std::string> owned;
    Model model;
    // Exercise compaction of the routing request array across multiple windows.
    for (size_t i = 0; i < 2 * axiom::UringRead::BatchWindow() + 7; ++i) {
        const auto key = "memory-" + std::to_string(i);
        owned.push_back(key); model[key] = "value-" + std::to_string(i);
        Ok(db.Put({}, key, model[key]));
    }
    Ok(db.Put({}, "empty", "")); model["empty"] = "";
    Ok(db.Delete({}, "deleted"));
    Ok(db.Put({}, "range-b", "after-range")); model["range-b"] = "after-range";
    owned.insert(owned.end(), {"empty", "deleted", "range-b", owned.front()});
    const axiom::ReadOptions latest{db.GetSnapshot()};
    const auto check = [&](const axiom::ReadOptions& read, const std::vector<std::string>& names,
                           const Model& expected) {
        std::vector<axiom::Slice> keys; for (const auto& key : names) keys.emplace_back(key);
        std::vector<std::vector<uint8_t>> values(keys.size(), std::vector<uint8_t>{255});
        std::vector<axiom::Status> statuses(keys.size());
        Ok(db.MultiGet(read, keys.data(), keys.size(), values.data(), statuses.data()));
        for (size_t i = 0; i < keys.size(); ++i) {
            const auto found = expected.find(names[i]);
            Require(found == expected.end() ? statuses[i].IsNotFound() : statuses[i].ok(),
                    "memory-winner batch presence mismatch");
            Require(found == expected.end() ? values[i].empty() :
                    std::string(values[i].begin(), values[i].end()) == found->second,
                    "memory-winner batch bytes mismatch");
        }
    };
    auto routing = axiom::DatabaseSnapshotTestPeer::HoldRouting(db);
    auto reading = std::async(std::launch::async, [&] { check(latest, owned, model); });
    const bool ready = reading.wait_for(5s) == std::future_status::ready;
    routing.unlock(); // Release the test dependency even when the invariant fails.
    reading.get();
    Require(ready, "authoritative memory batch waited for unrelated disk routing");
    // Interleave unresolved disk/missing keys with memory winners, preserving
    // original output positions after compacting only the routing requests.
    owned.insert(owned.begin() + 1, "disk"); model["disk"] = "disk-base";
    owned.insert(owned.begin() + 3, "missing");
    owned.push_back("range-a");
    check(latest, owned, model);
    check(old, {"empty", "deleted", "range-a", "range-b", "memory-0", "disk"},
          {{"empty", "disk-base"}, {"deleted", "disk-base"}, {"range-a", "disk-base"},
           {"range-b", "disk-base"}, {"disk", "disk-base"}});
    db.ForceFlush();
    // The published bound rises on handoff; both retained views remain valid.
    check(latest, owned, model);
    check(old, {"empty", "deleted", "range-a", "range-b", "memory-0", "disk"},
          {{"empty", "disk-base"}, {"deleted", "disk-base"}, {"range-a", "disk-base"},
           {"range-b", "disk-base"}, {"disk", "disk-base"}});
    std::cout << "PASS batch memory winners bypass routing, mixed output mapping and flush handoff\n";
}
void IteratorObservedDemand(const std::string& directory) {
    axiom::Database db(Config(directory));
    const auto key = [](size_t n) { return "demand" + std::to_string(100000 + n); };
    const auto value = [](size_t n) { return std::string(128, static_cast<char>('a' + n % 26)); };
    for (size_t n = 0; n < 4096; ++n) Ok(db.Put({}, key(n), value(n)));
    const axiom::ReadOptions read{db.GetSnapshot()};
    // Later publications cannot change a learned window's retained view.
    for (size_t n = 0; n < 4096; n += 17) Ok(db.Delete({}, key(n)));
    for (bool flushed : {false, true}) {
        if (flushed) db.ForceFlush();
        auto cursor = db.NewIterator(read);
        auto interleaved = db.NewIterator(read);
        for (bool reverse : {false, true}) {
            // Both changing demand and seek-only reuse use the same iterator.
            for (size_t count : {size_t{0}, size_t{3}, size_t{17}, size_t{61}, size_t{200}, size_t{0}}) {
                for (size_t repeat = 0; repeat < 3; ++repeat) {
                    const size_t start = 1000 + repeat * 250;
                    const auto before = db.GetScanStats();
                    if (reverse) cursor->SeekForPrev(key(start)); else cursor->Seek(key(start));
                    for (size_t step = 0; step <= count; ++step) {
                        const auto expected = reverse ? start - step : start + step;
                        Require(cursor->Valid() && cursor->key().ToString() == key(expected) &&
                                cursor->value().ToString() == value(expected),
                                "learned iterator demand changed a snapshot result");
                        if (step != count) {
                            if (reverse) cursor->Prev(); else cursor->Next();
                        }
                    }
                    Ok(cursor->status());
                    const auto after = db.GetScanStats();
                    if (repeat != 0 && count <= 61) {
                        Require(after.scans - before.scans == 1,
                                "reused short iterator restarted its scan");
                        Require(after.items - before.items == count + 1,
                                "reused iterator materialized unused records");
                    }
                    // Another cursor may overwrite the thread-local scan
                    // workspace; completed iterator results remain owned.
                    const auto held_key = cursor->key().ToString();
                    const auto held_value = cursor->value().ToString();
                    interleaved->Seek(key(3500));
                    Require(cursor->key().ToString() == held_key &&
                            cursor->value().ToString() == held_value,
                            "iterator lookahead retained thread-local scratch");
                    if (count != 0 && repeat == 2) {
                        if (reverse) { cursor->Next(); cursor->Prev(); }
                        else { cursor->Prev(); cursor->Next(); }
                        Require(cursor->Valid() && cursor->key().ToString() == held_key &&
                                cursor->value().ToString() == held_value,
                                "iterator lookahead direction reversal changed its result");
                    }
                }
            }
        }
    }
    std::cout << "PASS observed iterator demand, snapshot ownership and direction changes\n";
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
void RangeSeekWork(const std::string& directory, bool flushed_range, bool compacted_range = false) {
    auto config = Config(directory);
    config.k_l0 = 8; config.k_general = 8;
    config.max_memtable_size = 2u << 20;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    auto owner = std::make_unique<axiom::Database>(config);
    auto& db = *owner;
    Ok(db.Put({}, "a", "left"));
    for (size_t i = 0; i < 4096; ++i)
        Ok(db.Put({}, "r" + std::to_string(100000 + i), std::string(128, 'o')));
    Ok(db.Put({}, "z", "right"));
    db.ForceFlush();
    const axiom::ReadOptions old{db.GetSnapshot()};
    Ok(db.DeleteRange("r100000", "r104096"));
    if (flushed_range) db.ForceFlush();
    if (compacted_range) Ok(db.CompactRange());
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
              << " compacted=" << compacted_range
              << " decoded=" << after.pages_decoded - before.pages_decoded << '\n';
    if (compacted_range) {
        // A newer point in the SAME compacted run must invalidate the range
        // jump, even while older versions are retained for a reader.
        db.ForceFlush();
        Ok(db.CompactRange());
        for (bool reverse : {false, true}) {
            if (reverse) iterator->SeekForPrev("r103000");
            else iterator->Seek("r101000");
            Require(iterator->Valid() && iterator->key().ToString() == "r102050" &&
                    iterator->value().ToString() == "newer", "compacted range skipped newer point");
        }
        historical->Seek("r101000");
        Require(historical->Valid() && historical->key().ToString() == "r101000",
                "compacted newer point erased old snapshot");
        historical.reset();
        iterator.reset();
        owner.reset();
        axiom::Database reopened(config);
        auto restored = reopened.NewIterator({});
        restored->Seek("r101000");
        Require(restored->Valid() && restored->key().ToString() == "r102050" &&
                restored->value().ToString() == "newer", "reopen skipped newer point");
        restored->SeekForPrev("r103000");
        Require(restored->Valid() && restored->key().ToString() == "r102050",
                "reopen reverse skipped newer point");
    }
}

void EqualSequenceRange(const std::string& directory) {
    const auto config = Config(directory);
    uint64_t sequence = 0;
    {
        axiom::Database db(config);
        Ok(db.Put({}, "a", "left"));
        Ok(db.Put({}, "z", "right"));
        Ok(db.Put({}, "m", "equal"));
        std::vector<uint8_t> value;
        Ok(db.GetWithSeq({}, "m", &value, &sequence));
        db.ForceFlush();
    }
    // The public writer reserves distinct sequences. Construct the supported
    // on-disk equality case explicitly; equality must never authorize a jump.
    size_t runs = 0;
    for (const auto& file : std::filesystem::directory_iterator(directory)) {
        if (file.path().extension() != ".rmeta") continue;
        axiom::BucketMetadata md;
        Require(!md.load_from_disk(directory, file.path().stem().string()), "load equal-sequence run");
        Require(md.point_max_seq == sequence, "fixture point bound mismatch");
        axiom::RangeTombstoneIndex index;
        Ok(axiom::RangeTombstoneIndex::Build({{"m", "n", sequence}},
            config.max_memtable_size, &index));
        Ok(axiom::RangeTombstoneImage::Create(std::move(index),
            config.max_memtable_size, &md.range_tombstones));
        Require(!md.save_runmeta_atomic(directory), "persist equal-sequence range");
        ++runs;
    }
    Require(runs == 1, "equal-sequence fixture did not create one run");
    axiom::Database reopened(config);
    auto iterator = reopened.NewIterator({});
    iterator->Seek("m");
    Require(iterator->Valid() && iterator->key().ToString() == "m" &&
            iterator->value().ToString() == "equal", "range skipped equal-sequence point");
    iterator->SeekForPrev("m");
    Require(iterator->Valid() && iterator->key().ToString() == "m",
            "reverse range skipped equal-sequence point");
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

void SnapshotPublicationIndependence(const std::string& directory) {
    using namespace std::chrono_literals;
    axiom::Database db(Config(directory));
    const Model expected{{"a", "old-a"}, {"b", "old-b"}, {"c", "old-c"}};
    for (const auto& [key, value] : expected) Ok(db.Put({}, key, value));
    const axiom::ReadOptions read{db.GetSnapshot()};
    axiom::WriteBatch newer;
    Ok(newer.Put("a", "new-a"));
    Ok(newer.Delete("b"));
    Ok(newer.Put("later", "new-key"));
    Ok(db.Write(newer));
    Ok(db.DeleteRange("c", "d"));

    for (bool flushed : {false, true}) {
        if (flushed) db.ForceFlush();
        auto publication = axiom::DatabaseSnapshotTestPeer::BeginPublication(db);
        auto reading = std::async(std::launch::async, [&] {
            std::vector<axiom::Slice> keys;
            for (const auto& [key, value] : expected) {
                keys.push_back(key);
                std::vector<uint8_t> actual;
                Ok(db.Get(read, key, &actual));
                Require(std::string(actual.begin(), actual.end()) == value,
                        "later publication changed a snapshot Get");
            }
            std::vector<std::vector<uint8_t>> values(keys.size());
            std::vector<axiom::Status> statuses(keys.size());
            Ok(db.MultiGet(read, keys.data(), keys.size(), values.data(), statuses.data()));
            for (size_t i = 0; i < keys.size(); ++i) {
                Ok(statuses[i]);
                Require(std::string(values[i].begin(), values[i].end()) == expected.at(keys[i].ToString()),
                        "later publication changed snapshot MultiGet");
            }
            auto iterator = db.NewIterator(read);
            Walk(*iterator, expected);
        });
        const bool ready = reading.wait_for(5s) == std::future_status::ready;
        // Always release before joining, including when the regression fails.
        publication.Release();
        reading.get();
        Require(ready, "fixed snapshot waited for a later logical publication");
    }
}

void RecentValidationWithoutOldRouting(const std::string& directory) {
    using namespace std::chrono_literals;
    // Repeat after open reconstructs the publication bound from run metadata.
    for (unsigned open = 0; open < 2; ++open) {
        axiom::Database db(Config(directory));
        Ok(db.Put({}, "old", "disk"));
        Ok(db.Put({}, "deleted", "disk"));
        db.ForceFlush();
        const auto snapshot = db.GetSnapshot();
        Ok(db.Put({}, "memory", std::to_string(open)));
        Ok(db.Delete({}, "deleted"));
        const axiom::ReadOptions current{db.GetSnapshot()};
        const auto check = [&](const char* key, bool expected) {
            bool changed = !expected;
            Ok(db.HasWriteSince(key, snapshot, &changed));
            Require(changed == expected, std::string("incorrect conflict coverage for ") + key);
        };
        // A route publisher is deliberately held. A recent conflict lookup
        // must still finish using its memory owners when every run is older.
        auto routing = axiom::DatabaseSnapshotTestPeer::HoldRouting(db);
        auto checking = std::async(std::launch::async, [&] {
            check("old", false);
            check("absent", false);
            check("memory", true);
            check("deleted", true);
            for (const auto& read : {axiom::ReadOptions{}, current}) {
                std::vector<uint8_t> value;
                Ok(db.Get(read, "memory", &value));
                Require(std::string(value.begin(), value.end()) == std::to_string(open),
                        "memory winner changed while disk routing was held");
                Require(db.Get(read, "deleted", &value).IsNotFound(),
                        "memory tombstone required routing or resurrected an older disk value");
            }
        });
        const bool ready = checking.wait_for(5s) == std::future_status::ready;
        routing.unlock(); // Release even on failure before joining the reader.
        checking.get();
        Require(ready, "recent conflict validation waited on wholly older disk routing");
        db.ForceFlush();
        check("old", false);
        check("memory", true);
        check("deleted", true);
        Ok(db.DeleteRange("range-", "range-z"));
        db.ForceFlush();
        check("range-key", true); // Includes a range-only, route-free run.
    }
}

void MemtableSequencePruning(const std::string& directory) {
    using namespace std::chrono_literals;
    axiom::Database db(Config(directory));
    Ok(db.Put({}, "older", "before"));
    const auto after_memory = db.GetSnapshot();
    auto old_tables = axiom::DatabaseSnapshotTestPeer::HeldTables(db);
    auto validating = std::async(std::launch::async, [&] {
        for (const char* key : {"older", "absent"}) {
            bool changed = true;
            Ok(db.HasWriteSince(key, after_memory, &changed));
            Require(!changed, "older memtable conflicted with a newer snapshot");
        }
    });
    const bool skipped_old = validating.wait_for(5s) == std::future_status::ready;
    old_tables.Release();
    validating.get();
    Require(skipped_old, "conflict validation probed a wholly older memtable");
    Ok(db.Put({}, "older", "after"));
    bool changed = false;
    Ok(db.HasWriteSince("older", after_memory, &changed));
    Require(changed, "pruning lost a newly extended memtable sequence range");
    db.ForceFlush();
    const axiom::ReadOptions disk_snapshot{db.GetSnapshot()};
    Ok(db.Put({}, "future", "newer"));
    auto new_tables = axiom::DatabaseSnapshotTestPeer::HeldTables(db);
    auto reading = std::async(std::launch::async, [&] {
        std::vector<uint8_t> value;
        Require(db.Get(disk_snapshot, "future", &value).IsNotFound(),
                "snapshot admitted a wholly newer memtable");
        Ok(db.Get(disk_snapshot, "older", &value));
        Require(std::string(value.begin(), value.end()) == "after",
                "skipping newer memory lost the visible disk value");
    });
    const bool skipped_new = reading.wait_for(5s) == std::future_status::ready;
    new_tables.Release();
    reading.get();
    Require(skipped_new, "snapshot read probed a wholly newer memtable");
    Ok(db.HasWriteSince("future", disk_snapshot.snapshot, &changed));
    Require(changed, "pruning skipped a relevant recent mutation");
}

void LockedBatchValidation(const std::string& directory) {
    using namespace std::chrono_literals;
    const std::string binary("key\0tail", 8);
    for (unsigned open = 0; open < 2; ++open) {
        axiom::Database db(Config(directory));
        Ok(db.Put({}, "old", "disk"));
        Ok(db.Put({}, "deleted", "disk"));
        db.ForceFlush();
        const auto snapshot = db.GetSnapshot();
        Ok(db.Put({}, "memory", "new"));
        Ok(db.Put({}, binary, ""));
        Ok(db.Put({}, "", "empty key"));
        Ok(db.Delete({}, "deleted"));
        // No writer changes these keys during validation, satisfying the
        // method's ownership precondition without coupling to the facade.
        const auto check = [&](std::initializer_list<axiom::Slice> keys, bool expected) {
            bool changed = !expected;
            Ok(db.HasWritesSinceLocked(keys.begin(), keys.size(), snapshot, &changed));
            Require(changed == expected, "batch conflict coverage mismatch");
        };
        const auto memory_checks = [&] {
            check({}, false);
            check({"old", "absent", "old"}, false);
            check({"absent", "memory"}, true);
            check({"old", "deleted"}, true);
            check({"old", binary}, true);
            check({"old", ""}, true);
        };
        // Neither wholly older disk routing nor an unrelated atomic
        // publication is a dependency when these keys are already owned.
        auto routing = axiom::DatabaseSnapshotTestPeer::HoldRouting(db);
        auto publication = axiom::DatabaseSnapshotTestPeer::BeginPublication(db);
        auto checking = std::async(std::launch::async, memory_checks);
        const bool ready = checking.wait_for(5s) == std::future_status::ready;
        publication.Release();
        routing.unlock();
        checking.get();
        Require(ready, "owned-key validation waited on unrelated publication or old routing");
        db.ForceFlush();
        memory_checks(); // Now every changed point is reached through disk.
        Ok(db.DeleteRange("range-", "range-z"));
        check({"old", "range-key"}, true);
        db.ForceFlush();
        check({"old", "range-key"}, true); // Route-free range-only run.
        bool changed = true;
        Require(db.HasWritesSinceLocked(nullptr, 1, snapshot, &changed).IsInvalidArgument() && !changed,
                "invalid key array was accepted");
        Require(db.HasWritesSinceLocked(nullptr, 0, {}, &changed).IsInvalidArgument(),
                "unretained conflict snapshot was accepted");
    }
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-database-snapshots-" + std::to_string(getpid()));
    try {
        ModelAndLifetime((root / "unaligned").string(), false);
        ModelAndLifetime((root / "aligned").string(), true);
        BatchWaveAndBinaryBounds((root / "batch-wave").string());
        BatchPreparationOverlap((root / "batch-preparation").string());
        BatchMemoryWinnersWithoutRouting((root / "batch-memory-routing").string());
        IteratorObservedDemand((root / "iterator-demand").string());
        ReverseVisibilityWork((root / "reverse-newer").string(), false);
        ReverseVisibilityWork((root / "reverse-mixed").string(), true);
        RangeSeekWork((root / "range-memory").string(), false);
        RangeSeekWork((root / "range-disk").string(), true);
        RangeSeekWork((root / "range-compacted").string(), true, true);
        EqualSequenceRange((root / "range-equal-sequence").string());
        AtomicBatches((root / "batches").string());
        SnapshotPublicationIndependence((root / "publication-independent").string());
        RecentValidationWithoutOldRouting((root / "recent-validation").string());
        LockedBatchValidation((root / "locked-batch-validation").string());
        MemtableSequencePruning((root / "memtable-pruning").string());
        std::cout << "PASS snapshot model through memory, flush, compaction, deletes and lifetime\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
