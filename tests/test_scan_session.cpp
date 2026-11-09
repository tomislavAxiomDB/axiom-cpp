// A forward iterator continues one scan session across refills. Between calls
// it holds no memtable reader credit, so flushes may retire the sets it borrows
// from; it must then reopen after its last key. Older versions and deletions
// of a key returned at the end of one refill must stay hidden in the next.
#include "database.h"

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
// Registers the active set a second time, as a rotation does when it moves the
// active set into the flush queue between a scan's two registration steps.
struct ScanSessionTestPeer {
    static MemtableSet* Active(Database& db) { return db.active_memtable_set_.load(); }
    static void Duplicate(Database& db, MemtableSet* set) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_);
        db.flushing_sets_.push_back(set);
    }
    static void Unduplicate(Database& db, MemtableSet* set) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_);
        auto& sets = db.flushing_sets_;
        sets.erase(std::find(sets.begin(), sets.end(), set));
    }
};
}

namespace {
using Model = std::map<std::string, std::string>;
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }

std::string Key(size_t i) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "m/%05zu", i);
    return buffer;
}
// Large enough that one 16 KiB refill holds a few dozen records.
std::string Value(size_t i, size_t version) {
    std::string value = std::to_string(i) + "." + std::to_string(version) + ":";
    value.resize(600, static_cast<char>('a' + version % 26));
    return value;
}

axiom::DatabaseConfig Config(const std::string& path) {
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
    return config;
}

// Walks [m/, n/) and compares against the model. `between` runs after every
// returned record, while the session is suspended.
template <class Between>
void Walk(axiom::Database& db, const axiom::ReadOptions& base, const Model& expected,
          Between between) {
    axiom::ReadOptions read = base;
    const std::string lower = "m/", upper = "n/";
    read.iterate_lower_bound = lower;
    read.iterate_upper_bound = upper;
    auto iterator = db.NewIterator(read);
    iterator->SeekToFirst();
    size_t n = 0;
    for (const auto& [key, value] : expected) {
        Require(iterator->Valid(), "session walk ended early");
        Require(iterator->key().ToString() == key, "session walk returned a wrong key");
        Require(iterator->value().ToString() == value, "session walk returned a wrong version");
        between(n++);
        iterator->Next();
    }
    Require(!iterator->Valid(), "session walk returned an extra record");
    Ok(iterator->status());
}

// Every reader credit a suspended session takes must be returned exactly once,
// whether its capture named a set once or twice. A leaked credit leaves flush
// retirement spinning forever; an extra release corrupts the count.
void DuplicateCapture(const std::string& path) {
    axiom::Database db(Config(path));
    Model model;
    for (size_t i = 0; i < 400; ++i) {
        Ok(db.Put({}, Key(i), Value(i, 0)));
        model[Key(i)] = Value(i, 0);
    }
    auto* active = axiom::ScanSessionTestPeer::Active(db);
    Require(active && !active->HasReaders(), "fixture active set is busy");
    // Opened with one registration, resumed while the set is named twice.
    Walk(db, {}, model, [&](size_t n) {
        if (n == 30) axiom::ScanSessionTestPeer::Duplicate(db, active);
    });
    axiom::ScanSessionTestPeer::Unduplicate(db, active);
    Require(!active->HasReaders(), "resumed session leaked a reader credit");
    // Opened with two registrations, resumed while the set is named once.
    axiom::ScanSessionTestPeer::Duplicate(db, active);
    Walk(db, {}, model, [&](size_t n) {
        if (n == 30) axiom::ScanSessionTestPeer::Unduplicate(db, active);
    });
    Require(!active->HasReaders(), "reopened session leaked a reader credit");
    db.Shutdown();
}

void Run(const std::string& path) {
    axiom::Database db(Config(path));
    constexpr size_t kKeys = 3000;
    Model model;
    for (size_t i = 0; i < kKeys; ++i) {
        Ok(db.Put({}, Key(i), Value(i, 0)));
        model[Key(i)] = Value(i, 0);
    }
    db.ForceFlush();
    // Newer versions and deletions over the disk run: a key's two copies can
    // straddle a refill boundary.
    for (size_t i = 0; i < kKeys; i += 3) {
        Ok(db.Put({}, Key(i), Value(i, 1)));
        model[Key(i)] = Value(i, 1);
    }
    for (size_t i = 0; i < kKeys; i += 7) {
        Ok(db.Delete({}, Key(i)));
        model.erase(Key(i));
    }
    axiom::ReadOptions fixed;
    fixed.snapshot = db.GetSnapshot();
    const auto before = db.GetScanStats();
    Walk(db, fixed, model, [](size_t) {});
    const auto after = db.GetScanStats();
    // One positioned session serves the whole walk: the memory views are
    // prepared once, not once per refill.
    Require(after.scans - before.scans > 10, "walk did not span several refills");
    const uint64_t prepared = after.memtable_cursors - before.memtable_cursors;

    // An open session owns exclusive cursor scratch. A nested scan (including
    // a scan on another database) must not overwrite its pending heap heads,
    // captured owners, or forward/reverse comparator state.
    {
        const std::string other_path = path + "/nested-db";
        axiom::Database other(Config(other_path));
        Ok(other.Put({}, "other", "isolated"));
        Walk(db, fixed, model, [&](size_t n) {
            if (n % 37 != 0) return;
            axiom::Database::ScanBuffer rows;
            Ok(db.Scan(fixed, Key(n % kKeys), 7, &rows));
            Ok(other.Scan({}, "", 7, &rows));
            Require(rows.entries.size() == 1 &&
                axiom::Slice(rows.Key(0), rows.entries[0].key_len).ToString() == "other",
                "nested scan retained another database's cursor");
            auto reverse = db.NewIterator(fixed);
            reverse->SeekToLast();
            Require(reverse->Valid(), "nested reverse cursor is empty");
            Ok(reverse->status());
        });
        other.Shutdown();
    }

    // The same snapshot while later writes, deletions and flushes retire the
    // sets the suspended session borrowed records from.
    std::mt19937_64 random(20261015);
    size_t version = 2;
    Walk(db, fixed, model, [&](size_t n) {
        if (n % 97 == 40) {
            for (size_t j = 0; j < 150; ++j) {
                const size_t i = random() % kKeys;
                if (j % 5 == 0) Ok(db.Delete({}, Key(i)));
                else Ok(db.Put({}, Key(i), Value(i, version)));
            }
            ++version;
        }
        if (n % 400 == 200) db.ForceFlush();
    });
    Require(prepared != 0, "fixture did not create memtable cursors");

    // Latest reads after the churn agree with a fresh one-shot bounded scan.
    axiom::ReadOptions latest;
    Model current;
    {
        axiom::ReadOptions read;
        const std::string lower = "m/", upper = "n/";
        read.iterate_lower_bound = lower;
        read.iterate_upper_bound = upper;
        axiom::Database::ScanBuffer rows;
        Ok(db.Scan(read, {}, SIZE_MAX, &rows));
        for (size_t i = 0; i < rows.entries.size(); ++i)
            current[axiom::Slice(rows.Key(i), rows.entries[i].key_len).ToString()] =
                axiom::Slice(rows.Value(i), rows.entries[i].value_len).ToString();
    }
    Walk(db, latest, current, [](size_t) {});

    // A suspended session must not keep shutdown waiting, and destroying it
    // after shutdown touches no database state.
    axiom::ReadOptions read = fixed;
    const std::string lower = "m/", upper = "n/";
    read.iterate_lower_bound = lower;
    read.iterate_upper_bound = upper;
    auto held = db.NewIterator(read);
    held->SeekToFirst();
    for (int i = 0; i < 100 && held->Valid(); ++i) held->Next();
    Require(held->Valid(), "held iterator ended early");
    fixed.snapshot = {};
    db.Shutdown();
    Require(!held->Valid(), "iterator stayed valid after shutdown");
    held.reset();
}
}

int main() {
    const auto path = (std::filesystem::temp_directory_path() /
        ("axiom-scan-session-" + std::to_string(getpid()))).string();
    try {
        std::filesystem::create_directories(path);
        DuplicateCapture(path);
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        Run(path);
        std::filesystem::remove_all(path);
        std::cout << "scan session continuation, retirement reopen and shutdown passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(path);
        return 1;
    }
}
