// Exercise the production counter wiring, not just hand-built policy samples.
// Point and scan page counters have disjoint owners; the historical aggregate
// remains their sum. A scan (including cache hits) must not count against its
// own optional-fold allowance as if it were competing point-read work.
#include "database.h"
#include "io_account.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace axiom {
struct ScanFoldPolicyTestPeer {
    static ScanFoldPolicy::Sample Observe(Database& db, uint64_t now_ns) {
        db.ObserveScanFoldPolicy(now_ns);
        std::lock_guard<std::mutex> lock(db.scan_fold_mutex_);
        return db.scan_fold_policy_.previous_;
    }
    static ScanFoldPolicy::Sample ObserveNext(Database& db) {
        uint64_t now_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        {
            std::lock_guard<std::mutex> lock(db.scan_fold_mutex_);
            // Required compactions can sample even with idle folding disabled.
            // Advance the controlled test clock from the latest observation,
            // in the same clock domain, rather than making every later sample
            // stale as soon as a real coordinator observes the database.
            now_ns = std::max(now_ns, db.scan_fold_sample_ns_) + 1000000000ull;
        }
        return Observe(db, now_ns);
    }
    static uint64_t ScanPages(const Database& db) {
        return db.stat_scan_page_reads_.load(std::memory_order_relaxed);
    }
};
} // namespace axiom

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < key.size(); ++i) key[7 - i] = n >> (8 * i);
    return key;
}

void Check(size_t cache_bytes, const std::filesystem::path& dir) {
    axiom::DatabaseConfig config;
    config.data_directory = dir.string();
    config.disable_wal = true;
    config.size_tiered = true;
    config.fixed_run_size = true;
    config.align_small_records = true;
    config.k_l0 = 4;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 160;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.trlmap_bit_space_power = 16;
    config.trlmap_lookahead_bits = 8;
    config.trlmap_governor_fpr = 0;
    config.malloc_trim_interval_ms = 0;
    config.fold_idle_ms = 0;
    config.page_cache_bytes = cache_bytes;
    const std::vector<uint8_t> value(128, 0x5a);
    {
        axiom::Database db(config);
        for (uint64_t i = 0; i < 128; ++i) {
            const auto key = Key(i);
            Require(!db.Put(key.data(), key.size(), value.data(), value.size()),
                    "fixture Put failed");
        }
        db.ForceFlush();
        db.Shutdown();
    }
    {
        axiom::Database db(config); // Empty memtable and page cache, real SSTs.
        auto observe = [&] {
            auto sample = axiom::ScanFoldPolicyTestPeer::ObserveNext(db);
            Require(db.GetReadStats().page_reads == sample.get_pages +
                        axiom::ScanFoldPolicyTestPeer::ScanPages(db),
                    "aggregate page counter no longer equals point + scan pages");
            const auto reads = db.GetReadStats();
            const auto scans = db.GetScanStats();
            Require(reads.device_ops == sample.get_io_ops && reads.device_ns == sample.get_io_ns &&
                        scans.device_ops == sample.scan_io_ops && scans.device_ns == sample.scan_io_ns,
                    "public read-service statistics differ from policy inputs");
            return sample;
        };
        auto get = [&](uint64_t n) {
            const auto key = Key(n);
            std::vector<uint8_t> got;
            std::error_code ec;
            Require(db.Get(key.data(), key.size(), got, ec) && !ec && got == value,
                    "point value mismatch");
        };
        auto scan = [&](size_t limit) {
            const auto key = Key(0);
            std::vector<axiom::Database::ScanRecord> rows;
            std::error_code ec;
            Require(db.Scan(key.data(), key.size(), limit, rows, ec) && !ec &&
                        rows.size() == limit, "scan count mismatch");
            for (size_t i = 0; i < rows.size(); ++i) {
                const auto expected = Key(i);
                Require(rows[i].key == std::vector<uint8_t>(expected.begin(), expected.end()) &&
                            rows[i].value == value, "scan value mismatch");
            }
        };
        const auto initial = observe();
        const auto aggregate_before = db.GetReadStats().page_reads;
        get(0);
        const auto point = observe();
        const auto stale = axiom::ScanFoldPolicyTestPeer::Observe(db, initial.now_ns);
        Require(stale.now_ns == point.now_ns && stale.get_pages == point.get_pages,
                "delayed coordinator erased a newer foreground sample");
        Require(point.get_pages > initial.get_pages && point.pages == initial.pages,
                "physical point read was not attributed only to point demand");
        Require(point.get_io_ops > initial.get_io_ops && point.get_io_ns > initial.get_io_ns &&
                    point.scan_io_ops == initial.scan_io_ops && point.scan_io_ns == initial.scan_io_ns,
                "physical point service missing from production policy sample");
        Require(point.get_pages - initial.get_pages ==
                    db.GetReadStats().page_reads - aggregate_before,
                "point aggregate delta changed");
        get(0);
        const auto repeat = observe();
        Require(cache_bytes ? repeat.get_pages == point.get_pages
                            : repeat.get_pages > point.get_pages,
                "cached/uncached point attribution mismatch");
        Require(cache_bytes ? (repeat.get_io_ops == point.get_io_ops &&
                               repeat.get_io_ns == point.get_io_ns)
                            : (repeat.get_io_ops > point.get_io_ops &&
                               repeat.get_io_ns > point.get_io_ns),
                "cached/uncached point service attribution mismatch");
        scan(1);
        const auto short_scan = observe();
        Require(short_scan.get_pages == repeat.get_pages &&
                    short_scan.pages > repeat.pages && short_scan.scans == repeat.scans + 1,
                "scan pages contaminated point demand in production policy sampler");
        if (cache_bytes) {
            Require(short_scan.scan_io_pages == repeat.scan_io_pages,
                    "fully cached scan was charged device I/O");
            Require(short_scan.scan_io_ops == repeat.scan_io_ops &&
                        short_scan.scan_io_ns == repeat.scan_io_ns,
                    "fully cached scan was charged device service");
        }
        scan(128);
        const auto full_scan = observe();
        Require(full_scan.get_pages == short_scan.get_pages &&
                    full_scan.pages > short_scan.pages &&
                    full_scan.scan_io_pages > short_scan.scan_io_pages,
                "multi-page scan attribution mismatch");
        Require(full_scan.scan_io_ops > short_scan.scan_io_ops &&
                    full_scan.scan_io_ns > short_scan.scan_io_ns &&
                    full_scan.get_io_ops == short_scan.get_io_ops &&
                    full_scan.get_io_ns == short_scan.get_io_ns,
                "physical scan-wave service missing or charged to point reads");
#if AXIOM_INSTRUMENT
        // Background traffic and unrelated instances' process-global I/O must
        // never become this database's foreground byte demand. No I/O is
        // issued by these diagnostic-counter injections.
        auto& io = axiom::IoAccount::Instance();
        for (const auto cls : {axiom::IoAccount::kCompactRead, axiom::IoAccount::kCompactWrite,
                              axiom::IoAccount::kFlushWrite, axiom::IoAccount::kWalWrite,
                              axiom::IoAccount::kScanRead, axiom::IoAccount::kGetRead})
        {
            io[cls].bytes.fetch_add(1ull << 30, std::memory_order_relaxed);
            io[cls].ops.fetch_add(1ull << 20, std::memory_order_relaxed);
            io[cls].busy_ns.fetch_add(1ull << 40, std::memory_order_relaxed);
        }
        const auto unrelated = observe();
        Require(unrelated.scan_io_pages == full_scan.scan_io_pages &&
                    unrelated.get_io_pages == full_scan.get_io_pages &&
                    unrelated.scan_io_ops == full_scan.scan_io_ops &&
                    unrelated.scan_io_ns == full_scan.scan_io_ns &&
                    unrelated.get_io_ops == full_scan.get_io_ops &&
                    unrelated.get_io_ns == full_scan.get_io_ns &&
                    unrelated.scans == full_scan.scans && unrelated.gets == full_scan.gets,
                "unrelated/background device traffic contaminated foreground demand");
#endif
        const auto memory_key = Key(128);
        Require(!db.Put(memory_key.data(), memory_key.size(), value.data(), value.size()),
                "memtable fixture Put failed");
        get(128);
        const auto memory = observe();
        Require(memory.writes == full_scan.writes + 1 &&
                    memory.write_bytes == full_scan.write_bytes + memory_key.size() + value.size(),
                "successful foreground Put bytes/operations missing from policy sample");
        Require(memory.get_pages == full_scan.get_pages && memory.gets == full_scan.gets + 1,
                "memtable hit charged physical point-read work");
        Require(memory.scan_io_pages == full_scan.scan_io_pages &&
                    memory.get_io_pages == full_scan.get_io_pages,
                "memory hit generated foreground device bytes");
        Require(memory.scan_io_ops == full_scan.scan_io_ops &&
                    memory.scan_io_ns == full_scan.scan_io_ns &&
                    memory.get_io_ops == full_scan.get_io_ops &&
                    memory.get_io_ns == full_scan.get_io_ns,
                "memory hit generated foreground device service");
        db.Shutdown();
    }
}
} // namespace

int main() {
    try {
        ::setenv("AXIOM_WAL_DIRECT", "0", 1);
        ::setenv("AXIOM_WAL_SFR", "0", 1);
        ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
        auto pattern = (std::filesystem::temp_directory_path() /
                        "axiom-scan-fold-accounting.XXXXXX").string();
        char* made = ::mkdtemp(pattern.data());
        Require(made != nullptr, "mkdtemp failed");
        const std::filesystem::path root(made);
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
        } cleanup{root};
        Check(0, root / "uncached");
        Check(64u << 10, root / "cached");
        std::cout << "point/scan accounting stays disjoint across real SST reads, "
                     "scan waves, cache hits, memtable hits and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "scan fold accounting: " << error.what() << '\n';
        return 1;
    }
}
