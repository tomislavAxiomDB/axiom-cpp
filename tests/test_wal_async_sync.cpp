#include "database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

}  // namespace

int main(int argc, char** argv) {
    const bool pool = argc == 2 && std::string(argv[1]) == "--pool";
    if (argc != 1 && !pool) return 2;
    // Zero makes every eligible drain batch request a barrier. This exercises
    // single-flight rejection as well as the worker without adding sleeps.
    ::setenv("AXIOM_WAL_FSYNC_MS", "0", 1);
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-wal-async-sync-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{data_dir};
    std::error_code ec;
    std::filesystem::remove_all(data_dir, ec);

    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    if (pool) {
        std::filesystem::create_directories(data_dir);
        const auto backing = (data_dir / "pool.bin").string();
        axiom::storage::CreatePrewrittenFile(backing, 128ull << 20);
        config.data_directory = (data_dir / "logical").string();
        config.storage = {axiom::storage::Backend::PrewrittenFile, backing};
    }
    config.size_tiered = true;
    config.k_l0 = 128;
    config.num_memtables = 4;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 16u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.memtable_pipeline_budget_bytes = 128u << 20;
    config.max_immutable_memtable_sets = 4;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.malloc_trim_interval_ms = 0;

    constexpr size_t kWriters = 4;
    constexpr size_t kKeysPerWriter = 1024;
    constexpr size_t kWritesPerWriter = 25000;
    std::vector<std::array<uint8_t, 32>> expected(
        kWriters * kKeysPerWriter);

    axiom::Database::WalSyncTotals totals;
    {
        axiom::Database db(config);
        std::atomic<bool> failed{false};
        std::vector<std::thread> writers;
        for (size_t writer = 0; writer < kWriters; ++writer) {
            writers.emplace_back([&, writer] {
                for (size_t i = 0; i < kWritesPerWriter; ++i) {
                    const size_t index =
                        writer * kKeysPerWriter + i % kKeysPerWriter;
                    const auto key = Encode(index);
                    std::array<uint8_t, 32> value{};
                    const auto version = Encode(
                        (static_cast<uint64_t>(writer) << 56) | (i + 1));
                    std::copy(version.begin(), version.end(), value.begin());
                    std::copy(key.begin(), key.end(), value.begin() + 8);
                    std::fill(value.begin() + 16, value.end(),
                              static_cast<uint8_t>(i ^ writer));
                    if (db.Put(key.data(), key.size(), value.data(),
                               value.size())) {
                        failed.store(true, std::memory_order_relaxed);
                        return;
                    }
                    expected[index] = value;
                }
            });
        }
        for (std::thread& writer : writers) writer.join();
        if (failed.load(std::memory_order_relaxed)) {
            std::cerr << "concurrent WAL workload failed\n";
            return 1;
        }
        db.Shutdown();
        totals = db.GetWalSyncTotals();
        if (totals.requests == 0 || totals.completions != totals.requests ||
            totals.errors != 0 || totals.busy) {
            std::cerr << "async WAL sync did not settle: requests="
                      << totals.requests << " completions=" << totals.completions
                      << " errors=" << totals.errors
                      << " busy=" << totals.busy << '\n';
            return 1;
        }
    }

    // Shutdown must remain the complete durability/publication boundary: data
    // written while barriers were in flight must survive a fresh Database.
    {
        axiom::Database reopened(config);
        for (size_t i = 0; i < expected.size(); ++i) {
            const auto key = Encode(i);
            std::vector<uint8_t> actual;
            std::error_code get_error;
            if (!reopened.Get(key.data(), key.size(), actual, get_error) ||
                get_error || actual.size() != expected[i].size() ||
                std::memcmp(actual.data(), expected[i].data(), actual.size()) != 0) {
                std::cerr << "reopen mismatch at key " << i << ": "
                          << get_error.message() << '\n';
                return 1;
            }
        }
        reopened.Shutdown();
    }

    std::cout << "async WAL sync test passed: requests=" << totals.requests
              << " busy_skips=" << totals.busy_skips << '\n';
    return 0;
}
