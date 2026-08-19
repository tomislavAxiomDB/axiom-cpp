#include "database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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

bool CheckAll(axiom::Database& db,
              const std::vector<std::array<uint8_t, 32>>& expected) {
    for (size_t i = 0; i < expected.size(); ++i) {
        const auto key = Encode(i);
        std::vector<uint8_t> actual;
        std::error_code ec;
        if (!db.Get(key.data(), key.size(), actual, ec) || ec ||
            actual.size() != expected[i].size() ||
            std::memcmp(actual.data(), expected[i].data(), actual.size()) != 0) {
            std::cerr << "value mismatch for key " << i << ": "
                      << ec.message();
            if (actual.size() >= 8) {
                uint64_t version = 0;
                for (size_t b = 0; b < 8; ++b)
                    version = (version << 8) | actual[b];
                uint64_t wanted = 0;
                for (size_t b = 0; b < 8; ++b)
                    wanted = (wanted << 8) | expected[i][b];
                std::cerr << " actual_version=" << version
                          << " expected_version=" << wanted;
            }
            std::cerr << '\n' << db.DebugProbeKey(key.data(), key.size()) << '\n';
            return false;
        }
    }
    return true;
}

bool WriteRange(axiom::Database& db, uint64_t begin, uint64_t count,
                std::vector<std::array<uint8_t, 32>>& expected) {
    for (uint64_t i = begin; i < begin + count; ++i) {
        const size_t key_index = i % expected.size();
        const auto key = Encode(key_index);
        std::array<uint8_t, 32> value{};
        const auto version = Encode(i + 1);
        std::copy(version.begin(), version.end(), value.begin());
        std::copy(key.begin(), key.end(), value.begin() + 8);
        std::fill(value.begin() + 16, value.end(),
                  static_cast<uint8_t>(i * 131u));
        if (std::error_code ec = db.Put(
                key.data(), key.size(), value.data(), value.size())) {
            std::cerr << "Put failed at " << i << ": " << ec.message() << '\n';
            return false;
        }
        expected[key_index] = value;
    }
    return true;
}

bool WriteConcurrent(axiom::Database& db, uint64_t count,
                     std::vector<std::array<uint8_t, 32>>& expected) {
    constexpr size_t kWriters = 4;
    if (expected.size() % kWriters != 0 || count % kWriters != 0)
        return false;
    const size_t keys_per_writer = expected.size() / kWriters;
    const uint64_t writes_per_writer = count / kWriters;
    std::atomic<bool> failed{false};
    std::vector<std::thread> writers;
    writers.reserve(kWriters);
    for (size_t writer = 0; writer < kWriters; ++writer) {
        writers.emplace_back([&, writer] {
            for (uint64_t i = 0; i < writes_per_writer; ++i) {
                const size_t key_index =
                    writer * keys_per_writer + i % keys_per_writer;
                const auto key = Encode(key_index);
                std::array<uint8_t, 32> value{};
                const auto version = Encode(
                    (static_cast<uint64_t>(writer) << 56) | (i + 1));
                std::copy(version.begin(), version.end(), value.begin());
                std::copy(key.begin(), key.end(), value.begin() + 8);
                std::fill(value.begin() + 16, value.end(),
                          static_cast<uint8_t>((i * 131u) ^ writer));
                if (std::error_code ec = db.Put(
                        key.data(), key.size(), value.data(), value.size())) {
                    std::cerr << "concurrent Put failed: " << ec.message()
                              << '\n';
                    failed.store(true, std::memory_order_relaxed);
                    return;
                }
                // Each writer owns a disjoint key range.
                expected[key_index] = value;
            }
        });
    }
    for (std::thread& writer : writers) writer.join();
    return !failed.load(std::memory_order_relaxed);
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-coalesced-l0-" + std::to_string(::getpid()));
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
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = true;
    // Keep this test below the first L0 promotion so the durable .l0gen span
    // remains directly observable across reopen.
    config.k_l0 = 128;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.num_memtables = 2;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 64u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 2;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.malloc_trim_interval_ms = 0;

    constexpr size_t kKeys = 4096;
    constexpr uint64_t kFirstWrites = 600000;
    constexpr uint64_t kSecondWrites = 100000;
    std::vector<std::array<uint8_t, 32>> expected(kKeys);
    uint64_t coalesced_flushes = 0;
    uint64_t coalesced_inputs = 0;
    uint64_t max_batch = 0;

    {
        axiom::Database db(config);
        if (!WriteConcurrent(db, kFirstWrites, expected)) return 1;
        db.ForceFlush();
        coalesced_flushes = db.GetCoalescedL0FlushCount();
        coalesced_inputs = db.GetCoalescedL0InputSetCount();
        max_batch = db.GetCoalescedL0MaxBatch();
        if (coalesced_flushes == 0 || coalesced_inputs <= coalesced_flushes ||
            max_batch < 2) {
            std::cerr << "workload did not co-flush: flushes="
                      << coalesced_flushes << " input_sets=" << coalesced_inputs
                      << " max_batch=" << max_batch << '\n';
            return 1;
        }
        if (!CheckAll(db, expected)) return 1;
        db.Shutdown();
    }

    bool found_durable_span = false;
    for (const auto& entry : std::filesystem::directory_iterator(data_dir)) {
        if (entry.path().extension() != ".l0gen") continue;
        std::ifstream in(entry.path());
        uint64_t generation = 0;
        uint32_t slot = 0;
        uint32_t span = 1;
        if (in >> generation >> slot >> span && span > 1) {
            found_durable_span = true;
            break;
        }
    }
    if (!found_durable_span) {
        std::cerr << "no durable co-flush span marker found\n";
        return 1;
    }

    // Reopen validates per-SST TRL witnesses and span-aware ordinal recovery;
    // then append enough overwrites to rotate again. Reusing a slot covered by
    // the earlier span would overwrite a live bucket and this final reopen/read
    // check would fail.
    {
        axiom::Database reopened(config);
        if (!CheckAll(reopened, expected)) return 1;
        if (!WriteRange(reopened, kFirstWrites, kSecondWrites, expected)) return 1;
        reopened.Shutdown();
    }
    {
        axiom::Database reopened(config);
        if (!CheckAll(reopened, expected)) return 1;
        reopened.Shutdown();
    }

    // Exercise the other half of the contract: a co-flushed physical L0 run
    // still represents several logical size-tiered inputs, so K logical slots
    // (possibly fewer than K files) must promote as one complete generation.
    const std::filesystem::path promotion_dir = data_dir / "promotion";
    axiom::DatabaseConfig promotion_config = config;
    promotion_config.data_directory = promotion_dir.string();
    // Odd K exercises the generation-boundary singleton: slots 0-3 can pair,
    // while slot 4 must publish without waiting on the next generation.
    promotion_config.k_l0 = 5;
    std::vector<std::array<uint8_t, 32>> promoted_expected(kKeys);
    {
        axiom::Database db(promotion_config);
        if (!WriteConcurrent(db, kFirstWrites, promoted_expected)) return 1;
        db.ForceFlush();
        db.Shutdown();
        if (db.GetCoalescedL0FlushCount() == 0 ||
            db.GetCoalescedL0MaxBatch() < 2) {
            std::cerr << "promotion workload did not co-flush\n";
            return 1;
        }
        bool promoted = false;
        const axiom::BucketIdAllocator* allocator = db.GetBucketIdAllocator();
        for (size_t tier = 1; tier < allocator->NumTiers(); ++tier) {
            if (allocator->GetPhysicalRunCountInTier(
                    static_cast<uint32_t>(tier)) != 0) {
                promoted = true;
                break;
            }
        }
        if (!promoted) {
            std::cerr << "logical L0 generation was not promoted\n";
            return 1;
        }
    }
    {
        axiom::Database reopened(promotion_config);
        if (!CheckAll(reopened, promoted_expected)) return 1;
        reopened.Shutdown();
    }

    std::cout << "coalesced L0 flush test passed: flushes="
              << coalesced_flushes << " input_sets=" << coalesced_inputs
              << " max_batch=" << max_batch << '\n';
    return 0;
}
