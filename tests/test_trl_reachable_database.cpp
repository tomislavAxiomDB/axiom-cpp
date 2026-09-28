#include "database.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {
constexpr uint64_t kRecords = 300000;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (int i = 7; i >= 0; --i) { key[i] = static_cast<uint8_t>(n); n >>= 8; }
    return key;
}
std::vector<uint8_t> Value(uint64_t n, bool changed) {
    std::vector<uint8_t> value(changed ? 96 + n % 81 : 134,
                               static_cast<uint8_t>(n ^ (changed ? 0xa5 : 0x5a)));
    const auto key = Key(n);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}
axiom::DatabaseConfig Config(const std::string& path, bool sharing) {
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.k_l0 = 2;
    c.k_general = 8;
    c.l0_max_generations = 2;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_expected_entry_bytes = 128;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 2;
    c.merge_partitions = 4;
    c.disable_wal = true;
    c.align_small_records = true;
    c.trlmap_bit_space_power = 20;
    c.trlmap_lookahead_bits = 12;
    c.trlmap_governor_fill_target = .785;
    c.trlmap_governor_fpr = .025;
    c.page_cache_bytes = 64u << 10;
    c.page_cache_share_pipeline = sharing;
    c.malloc_trim_interval_ms = 0;
    c.fold_idle_ms = 20;
    return c;
}
void Verify(axiom::Database& db, bool changed) {
    std::atomic<uint64_t> errors{0};
    std::vector<std::thread> threads;
    for (uint64_t worker = 0; worker < 4; ++worker) threads.emplace_back([&, worker] {
        for (uint64_t n = worker; n < kRecords; n += 4) {
            const auto key = Key(n);
            std::vector<uint8_t> out;
            std::error_code error;
            if (!db.Get(key.data(), key.size(), out, error) || error ||
                out != Value(n, changed && n % 17 == 0)) ++errors;
        }
    });
    for (auto& thread : threads) thread.join();
    Require(errors == 0, "point contents differ before/after reopen");
    for (uint64_t start : {uint64_t{0}, uint64_t{129900}, kRecords - 73}) {
        const auto key = Key(start);
        std::vector<axiom::Database::ScanRecord> rows;
        std::error_code error;
        Require(db.Scan(key.data(), key.size(), 100, rows, error) && !error,
                "scan failed");
        Require(rows.size() == std::min<uint64_t>(100, kRecords - start), "wrong scan count");
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto expected_key = Key(start + i);
            Require(rows[i].key == std::vector<uint8_t>(expected_key.begin(), expected_key.end()) &&
                    rows[i].value == Value(start + i, changed && (start + i) % 17 == 0),
                    "scan order or content changed");
        }
    }
}
}  // namespace

int main() {
    std::string scratch;
    try {
        const char* base = std::getenv("TMPDIR");
        scratch = std::string(base ? base : "/tmp") + "/axiom-reachable-db.XXXXXX";
        Require(mkdtemp(scratch.data()) != nullptr, "mkdtemp failed");
        std::cout << "reachable database scratch=" << scratch << std::endl;
        for (bool sharing : {false, true}) {
            const auto c = Config(scratch + (sharing ? "/on" : "/off"), sharing);
            {
                axiom::Database db(c);
                std::atomic<uint64_t> errors{0};
                std::vector<std::thread> threads;
                for (uint64_t worker = 0; worker < 4; ++worker) threads.emplace_back([&, worker] {
                    for (uint64_t n = worker; n < kRecords; n += 4) {
                        const auto key = Key(n);
                        const auto value = Value(n, false);
                        if (db.Put(key.data(), key.size(), value.data(), value.size())) ++errors;
                    }
                });
                for (auto& thread : threads) thread.join();
                Require(errors == 0, "insertion failed");
                db.ForceFlush();
                Verify(db, false);
                db.Shutdown();
            }
            {
                axiom::Database db(c);
                Verify(db, false);
                for (uint64_t n = 0; n < kRecords; n += 17) {
                    const auto key = Key(n);
                    const auto value = Value(n, true);
                    Require(!db.Put(key.data(), key.size(), value.data(), value.size()), "overwrite failed");
                }
                db.ForceFlush();
                Verify(db, true);
                db.Shutdown();
            }
            {
                axiom::Database db(c);
                Verify(db, true);
                db.Shutdown();
            }
            std::cout << "reachable database PASS sharing=" << sharing << " records=" << kRecords
                      << " all-key checks=4 close/reopens=2 variable-size-overwrites=1\n";
        }
        std::filesystem::remove_all(scratch);  // Only this test's mkdtemp-owned disposable DBs.
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "reachable database FAIL: " << error.what()
                  << "; preserved scratch=" << scratch << '\n';
        return 1;
    }
}
