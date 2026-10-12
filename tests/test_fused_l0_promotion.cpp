#include "database.h"

#include <algorithm>
#include <array>
#include <chrono>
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
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
    return bytes;
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-fused-l0-" + std::to_string(::getpid()));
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
    config.size_tiered = true;
    config.fused_l0_promotion = true;
    // Keep the older memory-to-tier1 experiment isolated from the independent
    // L0 coalescing mechanism.
    config.coalesced_l0_flush = false;
    config.k_l0 = 4;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.num_memtables = 2;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 32u << 20;
    config.memtable_expected_entry_bytes = 48;
    config.max_immutable_memtable_sets = 2;
    config.flush_backlog_slowdown_sets = 1;
    config.flush_backlog_stop_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 2;
    config.merge_partitions = 2;
    config.malloc_trim_interval_ms = 0;

    constexpr size_t kKeys = 4096;
    // Cross the first downstream-capacity boundary.  Four fused L0 outputs
    // fill tier 1 in this geometry; the fifth used to deadlock because tier 1
    // looked only at physical L0 runs and ignored the queued memory tail that
    // made the upstream generation logically complete.
    constexpr size_t kWrites = 2000000;
    constexpr uint64_t kMinPromotions = 5;
    std::vector<std::array<uint8_t, 16>> expected(kKeys);
    uint64_t fused_promotions = 0;
    {
        axiom::Database db(config);
        for (size_t i = 0; i < kWrites; ++i) {
            const size_t key_index = i % kKeys;
            const auto key = Encode(key_index);
            std::array<uint8_t, 16> value{};
            const auto encoded_write = Encode(i + 1);
            std::copy(encoded_write.begin(), encoded_write.end(), value.begin());
            std::copy(key.begin(), key.end(), value.begin() + 8);
            if (std::error_code put_ec = db.Put(
                    key.data(), key.size(), value.data(), value.size())) {
                std::cerr << "Put failed at " << i << ": "
                          << put_ec.message() << '\n';
                return 1;
            }
            expected[key_index] = value;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(15);
        while (db.GetFusedL0PromotionCount() < kMinPromotions &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        fused_promotions = db.GetFusedL0PromotionCount();
        if (fused_promotions < kMinPromotions) {
            std::cerr << "workload did not cross the fused L0 downstream "
                         "capacity boundary: promotions="
                      << fused_promotions << " expected-at-least="
                      << kMinPromotions << '\n';
            return 1;
        }

        for (size_t i = 0; i < kKeys; ++i) {
            const auto key = Encode(i);
            std::vector<uint8_t> actual;
            std::error_code get_ec;
            if (!db.Get(key.data(), key.size(), actual, get_ec) || get_ec ||
                actual.size() != expected[i].size() ||
                std::memcmp(actual.data(), expected[i].data(), actual.size()) != 0) {
                std::cerr << "pre-shutdown value mismatch for key " << i
                          << ": " << get_ec.message() << '\n';
                return 1;
            }
        }
        db.Shutdown();
        const auto concurrency = db.GetCompactionConcurrencyStats();
        if (concurrency.active != 0 || concurrency.active_range_workers != 0) {
            std::cerr << "shutdown returned with an admitted compaction owner active\n";
            return 1;
        }
    }

    // Reopen reconstructs TRLMap solely from durable per-SST witnesses. This
    // catches both a missing output witness for memory records and premature
    // WAL/source retirement at the fused publication boundary.
    {
        axiom::Database reopened(config);
        for (size_t i = 0; i < kKeys; ++i) {
            const auto key = Encode(i);
            std::vector<uint8_t> actual;
            std::error_code get_ec;
            if (!reopened.Get(key.data(), key.size(), actual, get_ec) || get_ec ||
                actual.size() != expected[i].size() ||
                std::memcmp(actual.data(), expected[i].data(), actual.size()) != 0) {
                std::cerr << "reopen value mismatch for key " << i
                          << ": " << get_ec.message() << '\n';
                return 1;
            }
        }
        reopened.Shutdown();
        const auto concurrency = reopened.GetCompactionConcurrencyStats();
        if (concurrency.active != 0 || concurrency.active_range_workers != 0) {
            std::cerr << "reopen shutdown returned with an admitted compaction owner active\n";
            return 1;
        }
    }

    std::cout << "fused L0 promotion test passed: promotions="
              << fused_promotions << " keys=" << kKeys << '\n';
    return 0;
}
