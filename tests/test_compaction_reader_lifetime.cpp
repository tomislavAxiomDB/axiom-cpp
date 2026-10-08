#include "database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
    return bytes;
}

uint64_t Decode(const uint8_t* bytes) {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value = (value << 8) | bytes[i];
    return value;
}

std::array<uint8_t, 32> MakeValue(uint64_t key, uint64_t version) {
    std::array<uint8_t, 32> value{};
    const auto encoded_version = Encode(version);
    const auto encoded_key = Encode(key);
    const auto encoded_check_a = Encode(version ^ (key * 0x9e3779b97f4a7c15ULL));
    const auto encoded_check_b = Encode(~version ^ (key * 0xd6e8feb86659fd93ULL));
    std::copy(encoded_version.begin(), encoded_version.end(), value.begin());
    std::copy(encoded_key.begin(), encoded_key.end(), value.begin() + 8);
    std::copy(encoded_check_a.begin(), encoded_check_a.end(), value.begin() + 16);
    std::copy(encoded_check_b.begin(), encoded_check_b.end(), value.begin() + 24);
    return value;
}

bool ValidValue(uint64_t wanted_key, const std::vector<uint8_t>& value) {
    if (value.size() != 32 || Decode(value.data() + 8) != wanted_key)
        return false;
    const uint64_t version = Decode(value.data());
    const auto expected = MakeValue(wanted_key, version);
    return std::memcmp(value.data(), expected.data(), expected.size()) == 0;
}

}  // namespace

int main() {
    // Unit tests use buffered WAL I/O so the test measures route/run lifetime,
    // not whether the temporary filesystem implements direct I/O.
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-compaction-reader-lifetime-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{data_dir};
    std::error_code remove_ec;
    std::filesystem::remove_all(data_dir, remove_ec);

    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    config.size_tiered = true;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    config.k_l0 = 4;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.num_memtables = 4;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 48u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 4;
    config.num_flush_sort_threads = 4;
    config.num_compaction_threads = 4;
    config.merge_partitions = 2;
    // Force a publication frontier on almost every valid page. Records do not
    // align to 4 KiB, so this repeatedly creates the exact shape under test:
    // a key in the last closed fence chunk whose value tail occupies the first
    // durable page beyond that chunk.
    config.chunk_num_pages = 1;
    config.malloc_trim_interval_ms = 0;

    constexpr size_t kInitialKeys = 8192;
    constexpr size_t kWriters = 4;
    constexpr size_t kReaders = 4;
    constexpr uint64_t kWritesPerWriter = 250000;

    axiom::Database::CompactionConcurrencyStats concurrency{};
    uint64_t completed_reads = 0;
    {
        axiom::Database db(config);
        for (size_t key_index = 0; key_index < kInitialKeys; ++key_index) {
            const auto key = Encode(key_index);
            const auto value = MakeValue(key_index, 1);
            if (std::error_code ec = db.Put(
                    key.data(), key.size(), value.data(), value.size())) {
                std::cerr << "initial Put failed for key " << key_index
                          << ": " << ec.message() << '\n';
                return 1;
            }
        }

        std::atomic<bool> stop_readers{false};
        std::atomic<bool> failed{false};
        std::atomic<uint64_t> read_count{0};
        std::mutex failure_mutex;
        std::string failure;
        auto fail = [&](std::string message) {
            bool expected_false = false;
            if (failed.compare_exchange_strong(expected_false, true)) {
                std::lock_guard<std::mutex> lock(failure_mutex);
                failure = std::move(message);
            }
        };

        std::vector<std::thread> readers;
        readers.reserve(kReaders);
        for (size_t reader = 0; reader < kReaders; ++reader) {
            readers.emplace_back([&, reader] {
                uint64_t cursor = reader;
                while (!stop_readers.load(std::memory_order_acquire) &&
                       !failed.load(std::memory_order_relaxed)) {
                    const uint64_t key_index = cursor % kInitialKeys;
                    cursor += kReaders;
                    const auto key = Encode(key_index);
                    std::vector<uint8_t> actual;
                    std::error_code ec;
                    if (!db.Get(key.data(), key.size(), actual, ec) || ec ||
                        !ValidValue(key_index, actual)) {
                        fail("concurrent Get failed for key " +
                             std::to_string(key_index) + ": " + ec.message());
                        return;
                    }
                    read_count.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        std::vector<std::thread> writers;
        writers.reserve(kWriters);
        for (size_t writer = 0; writer < kWriters; ++writer) {
            writers.emplace_back([&, writer] {
                for (uint64_t i = 0;
                     i < kWritesPerWriter &&
                     !failed.load(std::memory_order_relaxed);
                     ++i) {
                    // Unique inserts keep merge outputs large enough for a
                    // deep-tier merge to overlap later L0 work. An overwrite-
                    // only 8K-key workload deduplicates every output to 8K and
                    // cannot exercise concurrency on a fast local filesystem.
                    const uint64_t key_index =
                        kInitialKeys +
                        static_cast<uint64_t>(writer) * kWritesPerWriter + i;
                    const uint64_t version =
                        2 + (static_cast<uint64_t>(writer) << 56) + i;
                    const auto key = Encode(key_index);
                    const auto value = MakeValue(key_index, version);
                    if (std::error_code ec = db.Put(
                            key.data(), key.size(), value.data(), value.size())) {
                        fail("concurrent Put failed: " + ec.message());
                        return;
                    }
                }
            });
        }

        for (std::thread& writer : writers) writer.join();
        stop_readers.store(true, std::memory_order_release);
        for (std::thread& reader : readers) reader.join();
        completed_reads = read_count.load(std::memory_order_relaxed);
        if (failed.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(failure_mutex);
            std::cerr << failure << '\n';
            return 1;
        }
        if (completed_reads < 1000) {
            std::cerr << "insufficient concurrent read coverage: "
                      << completed_reads << '\n';
            return 1;
        }

        db.Shutdown();
        concurrency = db.GetCompactionConcurrencyStats();
        if (concurrency.active != 0 || concurrency.active_range_workers != 0) {
            std::cerr << "shutdown left compaction work active\n";
            return 1;
        }
        if (concurrency.peak == 0) {
            std::cerr << "workload did not execute a compaction\n";
            return 1;
        }
        if (concurrency.peak_range_workers < 2) {
            std::cerr << "one logical merge failed to engage cooperative workers: peak="
                      << concurrency.peak_range_workers
                      << " tasks=" << concurrency.range_tasks << '\n';
            return 1;
        }
    }

    // Reopen validates that route retirement preserved the durable source/output
    // boundary while readers were continuously acquiring and releasing leases.
    {
        axiom::Database reopened(config);
        for (size_t key_index = 0; key_index < kInitialKeys; ++key_index) {
            const auto key = Encode(key_index);
            std::vector<uint8_t> actual;
            std::error_code ec;
            const auto expected = MakeValue(key_index, 1);
            if (!reopened.Get(key.data(), key.size(), actual, ec) || ec ||
                actual.size() != expected.size() ||
                std::memcmp(actual.data(), expected.data(),
                            actual.size()) != 0) {
                std::cerr << "reopen mismatch for key " << key_index
                          << ": " << ec.message() << '\n';
                return 1;
            }
        }
        // Sample every writer's unique range across its full age span. This
        // checks durable reconstruction without making the test's readback
        // time proportional to all one million inserted records.
        for (size_t writer = 0; writer < kWriters; ++writer) {
            for (uint64_t i = 0; i < kWritesPerWriter; i += 9973) {
                const uint64_t key_index =
                    kInitialKeys +
                    static_cast<uint64_t>(writer) * kWritesPerWriter + i;
                const uint64_t version =
                    2 + (static_cast<uint64_t>(writer) << 56) + i;
                const auto key = Encode(key_index);
                const auto expected = MakeValue(key_index, version);
                std::vector<uint8_t> actual;
                std::error_code ec;
                if (!reopened.Get(key.data(), key.size(), actual, ec) || ec ||
                    actual.size() != expected.size() ||
                    std::memcmp(actual.data(), expected.data(), actual.size()) != 0) {
                    std::cerr << "reopen mismatch for writer " << writer
                              << " insert " << i << ": " << ec.message()
                              << '\n';
                    return 1;
                }
            }
        }
        reopened.Shutdown();
    }

    std::cout << "compaction reader lifetime test passed: reads="
              << completed_reads << " peak_compactions=" << concurrency.peak
              << " visibility_transitions="
              << concurrency.visibility_transitions << '\n';
    return 0;
}
