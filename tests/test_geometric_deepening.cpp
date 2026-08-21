#include "bucket_id_allocator.h"
#include "database.h"
#include "trl_map.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

using namespace std::chrono_literals;

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1u - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8u;
    }
    return bytes;
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

axiom::DatabaseConfig BaseConfig(const std::filesystem::path& data_dir,
                                 uint32_t k_general) {
    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    config.size_tiered = true;
    config.k_l0 = 2;
    config.k_general = k_general;
    config.l0_max_generations = 2;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 64u << 10;
    config.memtable_expected_entry_bytes = 40;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 2;
    config.merge_partitions = 1;
    config.trlmap_bit_space_power = 16;
    config.trlmap_lookahead_bits = 12;
    config.trlmap_widen_fill_ratio = 0.0;
    config.trlmap_governor_fill_target = 0.0;
    config.malloc_trim_interval_ms = 0;
    return config;
}

std::vector<axiom::TRLMap::LevelConfig> BaseLevels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = 16;
        cfg.lookaheadBits = 12;
        cfg.valueBits = value_bits;
        cfg.valueMin = lo;
        cfg.valueMax = hi;
        levels.push_back(cfg);
    };
    add(1, 0, 1);    // L0 generation 0
    add(1, 2, 3);    // L0 generation 1
    add(2, 4, 7);    // tier 1: K=4
    add(1, 8, 9);    // tier 2: K=2, physically reserves 8..11
    add(0, 12, 12);  // stable bottom, physical generations 12..14
    return levels;
}

bool CheckAllocatorInsertion(const std::filesystem::path& data_dir) {
    axiom::BucketIdAllocator allocator(
        data_dir.string(), 14, {{0, 3}, {4, 7}, {8, 11}, {12, 14}});
    if (allocator.InsertTierAt(1, 4) != 1 ||
        allocator.NumTiers() != 5 ||
        allocator.TierRange(1) != std::make_pair(15u, 18u) ||
        allocator.TierRange(2) != std::make_pair(4u, 7u) ||
        allocator.TierRange(3) != std::make_pair(8u, 11u) ||
        allocator.TierRange(4) != std::make_pair(12u, 14u) ||
        allocator.TierOfBucket(12) != 4 ||
        allocator.TierOfBucket(15) != 1) {
        std::cerr << "allocator did not front-insert the appended range\n";
        return false;
    }
    if (allocator.InsertTierAt(1, 4) != 1 ||
        allocator.NumTiers() != 6 ||
        allocator.TierRange(1) != std::make_pair(19u, 22u) ||
        allocator.TierRange(2) != std::make_pair(15u, 18u) ||
        allocator.TierRange(3) != std::make_pair(4u, 7u) ||
        allocator.TierRange(4) != std::make_pair(8u, 11u) ||
        allocator.TierRange(5) != std::make_pair(12u, 14u) ||
        allocator.TierOfBucket(12) != 5 ||
        allocator.TierOfBucket(15) != 2 ||
        allocator.TierOfBucket(19) != 1) {
        std::cerr << "repeated front insertion changed physical tier identity\n";
        return false;
    }
    return true;
}

bool CheckCrashOrderRecovery(const std::filesystem::path& data_dir) {
    const axiom::DatabaseConfig config = BaseConfig(data_dir, 4);
    {
        axiom::Database db(config);
        db.Shutdown();
    }
    if (ReadFile(data_dir / "layout.meta").find("active_graded=3") ==
        std::string::npos) {
        std::cerr << "fresh geometric layout did not start at 4,2,1\n";
        return false;
    }

    // Simulate two durable physical preparations whose scalar layout.meta
    // publications never happen. Each v2 level is born at full K=4; reopen
    // must derive both from the authoritative append-only log and reconstruct
    // them newest-first in logical order.
    {
        axiom::TRLMap map(BaseLevels(), 1, data_dir.string(), false, 0.05, 0.785);
        axiom::TRLMap::LevelConfig extra;
        extra.bitSpacePower = 16;
        extra.lookaheadBits = 12;
        extra.valueBits = 2;
        extra.valueMin = 15;
        extra.valueMax = 18;
        if (!map.AddLevel(extra)) {
            std::cerr << "could not append crash-prefix geometric level\n";
            return false;
        }
        extra.valueMin = 19;
        extra.valueMax = 22;
        if (!map.AddLevel(extra)) {
            std::cerr << "could not append second crash-prefix geometric level\n";
            return false;
        }
    }

    {
        axiom::Database reopened(config);
        reopened.Shutdown();
    }
    const std::string repaired = ReadFile(data_dir / "layout.meta");
    if (repaired.find("active_graded=5") == std::string::npos) {
        std::cerr << "reopen did not repair layout.meta from durable TRL depth: "
                  << repaired;
        return false;
    }
    {
        axiom::TRLMap map(BaseLevels(), 1, data_dir.string(), false, 0.05, 0.785);
        const auto layout = map.GetLevelLayout();
        if (layout.size() != 7 || layout[4].cfg.valueBits != 0 ||
            layout[4].cfg.valueMin != 12 || layout[4].cfg.valueMax != 12 ||
            layout[2].cfg.valueMin != 4 || layout[2].cfg.valueMax != 7 ||
            layout[3].cfg.valueMin != 8 || layout[3].cfg.valueMax != 9 ||
            layout[5].cfg.valueMin != 15 || layout[5].cfg.valueMax != 18 ||
            layout[6].cfg.valueMin != 19 || layout[6].cfg.valueMax != 22) {
            std::cerr << "durable geometric layout changed physical bottom or "
                         "lost a prepared front tier\n";
            return false;
        }
    }
    return true;
}

bool CheckTailV1Reopen(const std::filesystem::path& data_dir) {
    const axiom::DatabaseConfig config = BaseConfig(data_dir, 4);
    {
        std::ofstream out(data_dir / "layout.meta", std::ios::trunc);
        out << "format=geometric-v1 k_l0=2 k_general=4 l0gens=2 "
               "active_graded=4 bottom_target=3/4\n";
        if (!out) return false;
    }
    {
        axiom::TRLMap map(BaseLevels(), 1, data_dir.string(), false, 0.05, 0.785);
        axiom::TRLMap::LevelConfig extra;
        extra.bitSpacePower = 16;
        extra.lookaheadBits = 12;
        extra.valueBits = 1;
        extra.valueMin = 15;
        extra.valueMax = 16;
        if (!map.AddLevel(extra)) return false;
        map.WidenLevelValueSpace(3, 4);
    }
    {
        axiom::Database reopened(config);
        reopened.Shutdown();
    }
    if (ReadFile(data_dir / "layout.meta").find("format=geometric-v1") ==
        std::string::npos) {
        std::cerr << "tail-v1 layout was silently converted to front-v2\n";
        return false;
    }
    return true;
}

bool CheckLegacyFixedReopen(const std::filesystem::path& data_dir) {
    axiom::DatabaseConfig config = BaseConfig(data_dir, 4);
    config.l0_max_generations = 4;
    const std::string legacy =
        "k_l0=2 k_general=4 levels=4 l0gens=4 "
        "l1runs=4 l2runs=2 bottom_vb=0\n";
    {
        std::ofstream out(data_dir / "layout.meta", std::ios::trunc);
        out << legacy;
        if (!out) {
            std::cerr << "could not create legacy fixed layout fixture\n";
            return false;
        }
    }
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = 16;
        cfg.lookaheadBits = 12;
        cfg.valueBits = value_bits;
        cfg.valueMin = lo;
        cfg.valueMax = hi;
        levels.push_back(cfg);
    };
    add(1, 0, 1);
    add(1, 2, 3);
    add(1, 4, 5);
    add(1, 6, 7);
    add(2, 8, 11);
    add(1, 12, 13);
    add(0, 14, 14);
    {
        axiom::TRLMap map(levels, 1, data_dir.string(), false, 0.05, 0.785);
    }
    {
        axiom::Database reopened(config);
        reopened.Shutdown();
    }
    if (ReadFile(data_dir / "layout.meta") != legacy) {
        std::cerr << "legacy fixed layout was silently reinterpreted as geometric\n";
        return false;
    }
    return true;
}

bool CheckLiveDeepening(const std::filesystem::path& data_dir) {
    const axiom::DatabaseConfig config = BaseConfig(data_dir, 4);
    constexpr uint64_t kWritesPerFlush = 1024;
    constexpr uint32_t kMaxFlushRounds = 192;
    uint64_t writes = 0;
    {
        axiom::Database db(config);
        for (uint32_t round = 0;
             round < kMaxFlushRounds &&
             db.GetGeometricDeepeningCount() == 0;
             ++round) {
            for (uint64_t i = 0; i < kWritesPerFlush; ++i, ++writes) {
                const auto key = Encode(writes);
                const auto value =
                    Encode(writes ^ UINT64_C(0xd6e8feb86659fd93));
                if (const std::error_code ec = db.Put(
                        key.data(), key.size(), value.data(), value.size())) {
                    std::cerr << "deepening workload Put failed at " << writes
                              << ": " << ec.message() << '\n';
                    return false;
                }
            }
            // One deterministic L0 cohort per round. Waiting for the cascade
            // to rest keeps the test's 3/4 ownership boundary structural
            // instead of depending on how far foreground writes outrun the
            // background workers on this host.
            db.ForceFlush();
            const auto round_deadline = std::chrono::steady_clock::now() + 5s;
            while (!db.CompactionQuiescent() &&
                   std::chrono::steady_clock::now() < round_deadline)
                std::this_thread::sleep_for(1ms);
            if (!db.CompactionQuiescent()) {
                std::cerr << "compaction cascade did not settle after forced "
                             "L0 cohort "
                          << round << '\n';
                return false;
            }
        }
        if (db.GetGeometricDeepeningCount() == 0) {
            std::cerr << "live workload never crossed the 3/4 bottom boundary "
                      << "after " << writes << " writes\n";
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + 15s;
        while (!db.CompactionQuiescent() &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        if (!db.CompactionQuiescent()) {
            std::cerr << "new-tier promotion did not settle\n";
            return false;
        }
        for (uint64_t i = 0; i < writes; i += 997) {
            const auto key = Encode(i);
            const auto expected = Encode(i ^ UINT64_C(0xd6e8feb86659fd93));
            std::vector<uint8_t> actual;
            std::error_code ec;
            if (!db.Get(key.data(), key.size(), actual, ec) || ec ||
                actual.size() != expected.size() ||
                std::memcmp(actual.data(), expected.data(), expected.size()) != 0) {
                std::cerr << "value mismatch after live deepening at key " << i
                          << ": " << ec.message() << '\n';
                return false;
            }
        }
        db.Shutdown();
    }
    if (ReadFile(data_dir / "layout.meta").find("active_graded=4") ==
        std::string::npos) {
        std::cerr << "live deepening did not persist active depth\n";
        return false;
    }
    {
        axiom::TRLMap map(BaseLevels(), 1, data_dir.string(), false, 0.05, 0.785);
        const auto layout = map.GetLevelLayout();
        if (layout.size() != 6 || layout[3].cfg.valueMin != 8 ||
            layout[3].cfg.valueMax != 9 || layout[4].cfg.valueBits != 0 ||
            layout[4].cfg.valueMin != 12 || layout[5].cfg.valueMin != 15 ||
            layout[5].cfg.valueMax != 18) {
            std::cerr << "live deepening did not append a full-K front tier\n";
            return false;
        }
    }
    {
        axiom::Database reopened(config);
        for (uint64_t i = 0; i < writes; i += 997) {
            const auto key = Encode(i);
            const auto expected = Encode(i ^ UINT64_C(0xd6e8feb86659fd93));
            std::vector<uint8_t> actual;
            std::error_code ec;
            if (!reopened.Get(key.data(), key.size(), actual, ec) || ec ||
                actual.size() != expected.size() ||
                std::memcmp(actual.data(), expected.data(), expected.size()) != 0) {
                std::cerr << "reopen mismatch after live deepening at key " << i
                          << ": " << ec.message() << '\n';
                return false;
            }
        }
        reopened.Shutdown();
    }
    return true;
}

}  // namespace

int main() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("axiom-geometric-deepening-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{root};
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "allocator", ec);
    std::filesystem::create_directories(root / "recovery", ec);
    std::filesystem::create_directories(root / "tail-v1", ec);
    std::filesystem::create_directories(root / "legacy", ec);
    std::filesystem::create_directories(root / "live", ec);
    if (ec) {
        std::cerr << "could not create test directories: " << ec.message() << '\n';
        return 1;
    }

    if (!CheckAllocatorInsertion(root / "allocator") ||
        !CheckCrashOrderRecovery(root / "recovery") ||
        !CheckTailV1Reopen(root / "tail-v1") ||
        !CheckLegacyFixedReopen(root / "legacy") ||
        !CheckLiveDeepening(root / "live"))
        return 1;

    std::cout << "geometric deepening test passed\n";
    return 0;
}
