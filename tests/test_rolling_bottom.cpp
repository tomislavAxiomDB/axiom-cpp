#include "bucket_id_allocator.h"
#include "database.h"
#include "trl_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(uint64_t index) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - i - 1] = static_cast<uint8_t>(index);
        index >>= 8;
    }
    return key;
}

std::vector<uint8_t> Value(uint64_t index, uint8_t version) {
    std::vector<uint8_t> value(32 + index % 97, version);
    const auto encoded = Key(index);
    std::copy(encoded.begin(), encoded.end(), value.begin());
    return value;
}

axiom::DatabaseConfig Config(const fs::path& directory) {
    axiom::DatabaseConfig c;
    c.data_directory = directory.string();
    c.size_tiered = true;
    c.rolling_bottom = true;
    c.k_l0 = 2;
    c.k_general = 8;
    c.l0_max_generations = 2;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10;
    c.memtable_expected_entry_bytes = 96;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.resident_pipeline_budget_bytes = 96u << 20;
    c.num_flush_threads = 2;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 2;
    c.merge_partitions = 2;
    c.disable_wal = true;
    c.trlmap_bit_space_power = 16;
    c.trlmap_lookahead_bits = 12;
    c.trlmap_widen_fill_ratio = 0;
    c.trlmap_governor_fill_target = 0;
    c.malloc_trim_interval_ms = 0;
    return c;
}

void Put(axiom::Database& db, uint64_t index, uint8_t version) {
    const auto key = Key(index);
    const auto value = Value(index, version);
    const auto ec = db.Put(key.data(), key.size(), value.data(), value.size());
    Require(!ec, "Put: " + ec.message());
}

void Get(axiom::Database& db, uint64_t index, uint8_t version) {
    const auto key = Key(index);
    std::vector<uint8_t> value;
    std::error_code ec;
    Require(db.Get(key.data(), key.size(), value, ec) && !ec &&
                value == Value(index, version),
            "Get mismatch at " + std::to_string(index) + ": " + ec.message());
}

void Settle(axiom::Database& db) {
    db.ForceFlush();
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!db.CompactionQuiescent() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    Require(db.CompactionQuiescent(), "cascade stuck: " + db.CompactionStateString());
}

void CheckGeometry(axiom::Database& db) {
    const auto* allocator = db.GetBucketIdAllocator();
    const auto layout = db.GetTRLMap()->GetLevelLayout();
    Require(layout.size() == allocator->NumTiers() + 1, "routing/depth mismatch");
    for (uint32_t tier = 1; tier < allocator->NumTiers(); ++tier) {
        const auto& cfg = layout.at(tier + 1).cfg;
        const uint32_t base = 4 + (tier - 1) * 8;
        const uint32_t span = cfg.valueMax - cfg.valueMin + 1;
        Require(allocator->TierRange(tier) == std::make_pair(base, base + 7),
                "append moved an existing physical tier");
        Require(cfg.valueMin == base && (span == 2 || span == 4 || span == 8) &&
                    cfg.valueBits == (span == 2 ? 1 : span == 4 ? 2 : 3),
                "non-graded routing window or singleton bottom");
        Require(db.RunsPerMergeForTier(tier) == span &&
                    db.TierHardCap(tier) == span,
                "merge trigger, admission and routing window diverged");
        for (const auto& run : allocator->GetCompleteRunsInTier(tier))
            Require(run.id >= base && run.id <= cfg.valueMax,
                    "physical run exceeds its routable window");
    }
    Require(layout.back().cfg.valueBits == 1, "ultimate tier is not K=2");
}

void CheckScan(axiom::Database& db, uint64_t start, size_t count,
               const std::vector<uint8_t>& versions) {
    std::vector<axiom::Database::ScanRecord> result;
    const auto key = Key(start);
    std::error_code ec;
    Require(db.Scan(key.data(), key.size(), count, result, ec) && !ec &&
                result.size() == count, "scan failed or short");
    for (size_t i = 0; i < count; ++i) {
        const auto expected = Key(start + i);
        Require(result[i].key == std::vector<uint8_t>(expected.begin(), expected.end()) &&
                    result[i].value == Value(start + i, versions.at(start + i)),
                "scan lost newest version or key order");
    }
}

// Live source retirement, two bottom IDs, asynchronous Get/Scan snapshots,
// both 2->4 and 4->8 empty-tier transitions, followed by durable reopen.
void Live(const fs::path& directory) {
    std::vector<uint8_t> versions;
    {
        axiom::Database db(Config(directory));
        for (uint64_t i = 0; i < 256; ++i) { Put(db, i, 1); versions.push_back(1); }
        Settle(db);
        std::atomic<bool> stop{false}, bad{false};
        std::thread reader([&] {
            try {
                const std::vector<uint8_t> stable(256, 1);
                while (!stop.load()) {
                    Get(db, 127, 1);
                    CheckScan(db, 120, 8, stable);
                }
            } catch (...) { bad = true; }
        });
        bool two_bottom = false, regraded_twice = false;
        try {
            for (size_t round = 0; round < 512; ++round) {
                for (size_t n = 0; n < 256; ++n) {
                    Put(db, versions.size(), 1);
                    versions.push_back(1);
                }
                // Duplicate versions distributed across live runs, never the
                // immutable prefix being checked by the concurrent reader.
                if (round > 2)
                    for (uint64_t i = 300; i < versions.size(); i += 997) {
                        const uint8_t version = static_cast<uint8_t>(2 + round % 200);
                        Put(db, i, version);
                        versions[i] = version;
                    }
                Settle(db);
                CheckGeometry(db);
                const auto* allocator = db.GetBucketIdAllocator();
                two_bottom |= allocator->GetCompleteRunsInTier(
                    static_cast<uint32_t>(allocator->NumTiers() - 1)).size() == 2;
                regraded_twice = allocator->NumTiers() >= 5 &&
                    db.TierAddressableWindow(2) == 8;
                if (two_bottom && regraded_twice) break;
            }
        } catch (...) {
            stop = true;
            reader.join();
            throw;
        }
        stop = true;
        reader.join();
        Require(!bad, "concurrent Get/Scan failed during append or retirement");
        Require(two_bottom && regraded_twice, "did not exercise two bottom runs and 2->4->8");
        for (uint64_t i = 0; i < versions.size(); ++i) Get(db, i, versions[i]);
        CheckScan(db, 0, versions.size(), versions);
        db.Shutdown();
    }
    {
        axiom::Database db(Config(directory));
        CheckGeometry(db);
        for (uint64_t i = 0; i < versions.size(); ++i) Get(db, i, versions[i]);
        CheckScan(db, 0, versions.size(), versions);
        db.Shutdown();
    }
}

std::string Read(const fs::path& path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

int Child(const char* executable, const char* mode, const fs::path& directory) {
    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (child == 0) {
        const rlimit no_core{0, 0};
        ::setrlimit(RLIMIT_CORE, &no_core);
        ::execl(executable, executable, mode, directory.c_str(), nullptr);
        ::_exit(99);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child, "waitpid failed");
    return status;
}

void CrashRecovery(const char* executable, const fs::path& directory) {
    {
        axiom::Database db(Config(directory));
        for (uint64_t i = 0; i < 256; ++i) Put(db, i, 1);
        Settle(db);
        db.Shutdown();
    }
    const int status = Child(executable, "--crash-child", directory);
    Require(WIFEXITED(status) && WEXITSTATUS(status) == 87,
            "production scheduler did not hit the durable append crash boundary");
    Require(Read(directory / "layout.meta").find("active_tiers=3") != std::string::npos,
            "crash happened after scalar metadata publication");
    {
        axiom::Database db(Config(directory));
        Require(db.GetBucketIdAllocator()->NumTiers() == 4,
                "reopen lost durable append ahead of scalar depth");
        for (uint64_t i = 0; i < 256; ++i) Get(db, i, 1);
        CheckScan(db, 0, 256, std::vector<uint8_t>(256, 1));
        Settle(db);
        CheckGeometry(db);
        db.Shutdown();
    }
    Require(Read(directory / "layout.meta").find("active_tiers=4") != std::string::npos,
            "recovery did not repair scalar metadata");
}

void RejectWrongMode(const char* executable, const fs::path& directory, bool rolling) {
    auto config = Config(directory);
    config.rolling_bottom = rolling;
    { axiom::Database db(config); db.Shutdown(); }
    const std::string before = Read(directory / "layout.meta");
    const int status = Child(executable, rolling ? "--legacy-open" : "--rolling-open", directory);
    Require((WIFEXITED(status) && WEXITSTATUS(status) == 1) ||
                (WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT),
            "incompatible mode silently opened an existing database");
    Require(Read(directory / "layout.meta") == before, "rejected mode rewrote metadata");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3) {
            auto config = Config(argv[2]);
            const std::string mode = argv[1];
            if (mode == "--legacy-open") config.rolling_bottom = false;
            if (mode == "--crash-child")
                ::setenv("AXIOM_TEST_ROLLING_CRASH_AFTER_LAYOUT_APPEND", "1", 1);
            axiom::Database db(config);
            if (mode == "--crash-child")
                for (uint64_t round = 0; round < 128; ++round) {
                    for (uint64_t i = 0; i < 256; ++i) Put(db, 1000000 + round * 256 + i, 1);
                    Settle(db);
                }
            db.Shutdown();
            return 0;
        }
        ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
        const bool carry = argc != 2 || std::string(argv[1]) != "--no-carry";
        ::setenv("AXIOM_EXACT_COHORT_CARRY", carry ? "1" : "0", 1);
        std::string pattern = (fs::temp_directory_path() / "axiom-bottom-k2-XXXXXX").string();
        Require(::mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        const fs::path root(pattern);
        for (const char* part : {"live", "crash", "legacy", "rolling"})
            fs::create_directory(root / part);
        Live(root / "live");
        CrashRecovery(argv[0], root / "crash");
        RejectWrongMode(argv[0], root / "legacy", false);
        RejectWrongMode(argv[0], root / "rolling", true);
        fs::remove_all(root); // Only this invocation's mkdtemp fixture.
        std::cout << "rolling bottom: live, concurrent reads/scans, regrading, reopen and crash PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "rolling bottom: " << error.what() << '\n';
        return 1;
    }
}
