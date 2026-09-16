#include "database.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

void EncodeBigEndian(uint64_t value, std::array<uint8_t, 8>& bytes) {
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-nowal-rotation-" + std::to_string(::getpid()));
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
    config.disable_wal = true;
    config.size_tiered = true;
    config.fixed_run_size = true;
    config.num_memtables = 8;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 64u << 20;
    config.memtable_expected_entry_bytes = 96;
    config.max_immutable_memtable_sets = 1;
    config.num_flush_threads = 4;
    config.num_compaction_threads = 2;
    config.merge_partitions = 2;
    config.malloc_trim_interval_ms = 0;

    // Start intentionally over-sharded. Two complete generations from four
    // stable writers must make the successor shrink from eight shards to four
    // without changing the aggregate set budget.
    constexpr size_t kThreads = 4;
    constexpr size_t kRecordsPerThread = 100000;
    std::atomic<size_t> errors{0};
    axiom::Database::StallTotals stalls;
    axiom::Database::MemtableShardStats shard_stats;
    {
        axiom::Database db(config);
        // The successor is a real resident owner, but it is not a logical L0
        // generation until rotation publishes it. Wait for background
        // construction and check both sides of that contract explicitly.
        const auto prepare_deadline = std::chrono::steady_clock::now() +
                                      std::chrono::seconds(2);
        while (db.GetMemtableMemoryStats().prepared_sets != 1 &&
               std::chrono::steady_clock::now() < prepare_deadline) {
            std::this_thread::yield();
        }
        const auto initial_memory = db.GetMemtableMemoryStats();
        const auto initial_pipeline = db.GetMemtablePipelineStats();
        const auto initial_shards = db.GetMemtableShardStats();
        if (initial_memory.active_sets != 1 ||
            initial_memory.prepared_sets != 1 ||
            initial_pipeline.live_reservations != 2 ||
            initial_pipeline.current_reserved_bytes >
                initial_pipeline.pipeline_budget_bytes ||
            initial_shards.generations != 1) {
            std::cerr << "prepared successor accounting/order wrong: active="
                      << initial_memory.active_sets << " prepared="
                      << initial_memory.prepared_sets << " reservations="
                      << initial_pipeline.live_reservations << " reserved="
                      << initial_pipeline.current_reserved_bytes << " budget="
                      << initial_pipeline.pipeline_budget_bytes << " generations="
                      << initial_shards.generations << '\n';
            return 1;
        }
        std::vector<std::thread> writers;
        writers.reserve(kThreads);
        for (size_t thread = 0; thread < kThreads; ++thread) {
            writers.emplace_back([&, thread] {
                std::array<uint8_t, 8> key{};
                std::array<uint8_t, 88> value{};
                value.fill(static_cast<uint8_t>(thread));
                for (size_t i = 0; i < kRecordsPerThread; ++i) {
                    EncodeBigEndian(thread * kRecordsPerThread + i, key);
                    if (db.Put(key.data(), key.size(), value.data(), value.size())) {
                        errors.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (auto& writer : writers) writer.join();
        stalls = db.GetStallTotals();
        db.Shutdown();
        shard_stats = db.GetMemtableShardStats();
    }

    if (errors.load(std::memory_order_relaxed) != 0) {
        std::cerr << "no-WAL writes failed: " << errors.load() << '\n';
        return 1;
    }

    size_t marker_files = 0;
    size_t wal_files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(data_dir)) {
        const std::string name = entry.path().filename().string();
        if (name.find(".marker") != std::string::npos) ++marker_files;
        if (entry.path().extension() == ".wal") ++wal_files;
    }
    if (marker_files < 2) {
        std::cerr << "test did not force multiple memtable flushes: markers="
                  << marker_files << '\n';
        return 1;
    }
    if (wal_files != 0) {
        std::cerr << "WAL-disabled database created WAL files: " << wal_files << '\n';
        return 1;
    }
#if AXIOM_INSTRUMENT
    if (stalls.rot_n == 0 || stalls.immut_n < stalls.rot_n ||
        stalls.rot_lock_ns == 0 || stalls.rot_alloc_ns == 0) {
        std::cerr << "rotation diagnostics missing: rotations=" << stalls.rot_n
                  << " immutable_checks=" << stalls.immut_n
                  << " rot_lock_ns=" << stalls.rot_lock_ns
                  << " rot_alloc_ns=" << stalls.rot_alloc_ns << '\n';
        return 1;
    }
#else
    // The benchmark build deliberately compiles these diagnostics out. Keep
    // validating actual flushes and shard lifecycle independently below.
    if (stalls.rot_n != 0 || stalls.immut_n != 0 ||
        stalls.rot_lock_ns != 0 || stalls.rot_alloc_ns != 0) {
        std::cerr << "disabled rotation diagnostics unexpectedly recorded work\n";
        return 1;
    }
#endif
    if (shard_stats.current_shards != kThreads ||
        shard_stats.shrinks == 0 || shard_stats.grows != 0 ||
        shard_stats.generations < 3) {
        std::cerr << "adaptive shard lifecycle wrong: current="
                  << shard_stats.current_shards
                  << " generations=" << shard_stats.generations
                  << " grows=" << shard_stats.grows
                  << " shrinks=" << shard_stats.shrinks << '\n';
        return 1;
    }

    std::cout << "no-WAL multi-rotation test passed: markers=" << marker_files
              << " wal_files=" << wal_files
              << " rotations=" << stalls.rot_n
              << " immutable_checks=" << stalls.immut_n
              << " shards=" << shard_stats.initial_shards << "->"
              << shard_stats.current_shards << '\n';
    return 0;
}
