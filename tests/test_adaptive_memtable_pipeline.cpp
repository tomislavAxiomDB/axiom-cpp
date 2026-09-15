#include "database.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {
constexpr size_t kThreads = 4;
constexpr size_t kPerThread = 100000;
constexpr size_t kRecords = kThreads * kPerThread;

void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < 8; ++i) { key[7 - i] = n & 255; n >>= 8; }
    return key;
}

std::array<uint8_t, 128> Value(uint64_t n) {
    std::array<uint8_t, 128> value{};
    uint64_t state = n + UINT64_C(0x9e3779b97f4a7c15);
    for (auto& byte : value) {
        state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
        byte = static_cast<uint8_t>(state * UINT64_C(2685821657736338717));
    }
    return value;
}

void Check(axiom::Database& db, uint64_t n) {
    const auto key = Key(n);
    const auto expected = Value(n);
    std::vector<uint8_t> actual;
    std::error_code error;
    Require(db.Get(key.data(), key.size(), actual, error) && !error &&
                actual == std::vector<uint8_t>(expected.begin(), expected.end()),
            "adaptive rotation/reopen lost or changed an acknowledged value");
}

axiom::DatabaseConfig Config(const std::filesystem::path& path) {
    axiom::DatabaseConfig c;
    c.data_directory = path.string();
    c.size_tiered = true;
    c.fixed_run_size = false;
    c.num_memtables = 2;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 64u << 10;
    c.max_adaptive_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 2u << 20;
    c.resident_pipeline_budget_bytes = 32u << 20;
    c.adaptive_memtable_pipeline = true;
    c.memtable_expected_entry_bytes = 128;
    c.max_immutable_memtable_sets = 4;
    c.num_flush_threads = 2;
    c.num_flush_sort_threads = 2;
    c.num_compaction_threads = 1;
    c.merge_partitions = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.trlmap_bit_space_power = 14;
    c.trlmap_lookahead_bits = 19;
    c.trlmap_governor_fill_target = 0.785;
    c.trlmap_governor_fpr = 0.05;
    c.trlmap_widen_poll_ms = 1;
    c.chunk_num_pages = 1;
    c.malloc_trim_interval_ms = 0;
    return c;
}

void CheckGrowth(const axiom::Database::MemtablePipelineStats& s) {
    Require(s.adaptive_growth_count != 0 &&
                s.adaptive_target_bytes > (128u << 10), "real rotations never grew");
    Require(s.adaptive_target_bytes <= (512u << 10) &&
                s.pipeline_budget_bytes > (2u << 20) &&
                s.pipeline_budget_bytes <= (8u << 20) &&
                s.resident_pipeline_budget_bytes > (32u << 20) &&
                s.resident_pipeline_budget_bytes <= (128u << 20),
            "target and derived cap growth diverged");
    Require(s.current_reserved_bytes <= s.pipeline_budget_bytes &&
                s.peak_reserved_bytes <= s.pipeline_budget_bytes &&
                s.compaction_workspace_reserved_bytes <=
                    s.resident_pipeline_budget_bytes - s.pipeline_budget_bytes,
            "physical reservation bound was exceeded");
}
}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
    char pattern[] = "/tmp/axiom-adaptive-pipeline-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    Require(created != nullptr, "mkdtemp failed");
    const std::filesystem::path path(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{path};

    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (child == 0) {
        axiom::Database db(Config(path));
        std::array<std::atomic<size_t>, kThreads> committed{};
        for (auto& count : committed) count.store(0, std::memory_order_relaxed);
        std::atomic<bool> done{false};
        std::thread reader([&] {
            while (!done.load(std::memory_order_acquire)) {
                for (size_t t = 0; t < kThreads; ++t) {
                    const size_t count = committed[t].load(std::memory_order_acquire);
                    if (count != 0) Check(db, t * kPerThread + count - 1);
                }
            }
        });
        std::vector<std::thread> writers;
        for (size_t t = 0; t < kThreads; ++t) writers.emplace_back([&, t] {
            for (size_t i = 0; i < kPerThread; ++i) {
                const uint64_t n = t * kPerThread + i;
                const auto key = Key(n); const auto value = Value(n);
                Require(!db.Put(key.data(), key.size(), value.data(), value.size()),
                        "adaptive insert failed");
                committed[t].store(i + 1, std::memory_order_release);
            }
        });
        for (auto& writer : writers) writer.join();
        done.store(true, std::memory_order_release);
        reader.join();
        db.ForceFlush();
        CheckGrowth(db.GetMemtablePipelineStats());
        // Durable flush completed, but omit graceful DB teardown. Reopen must
        // rebuild the live disk-size signal and tolerate any in-flight merge.
        ::_exit(0);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
                WEXITSTATUS(status) == 0, "adaptive load child failed");
    {
        axiom::Database reopened(Config(path));
        for (size_t n = 0; n < kRecords; ++n) Check(reopened, n);
        // Continued writes after recovery must use the same coupled policy.
        for (size_t n = kRecords; n < kRecords + 8192; ++n) {
            const auto key = Key(n); const auto value = Value(n);
            Require(!reopened.Put(key.data(), key.size(), value.data(), value.size()),
                    "post-recovery adaptive insert failed");
        }
        reopened.ForceFlush();
        CheckGrowth(reopened.GetMemtablePipelineStats());
        for (size_t n = kRecords; n < kRecords + 8192; ++n) Check(reopened, n);
        reopened.Shutdown();
    }
    std::cout << "adaptive pipeline: concurrent visibility, growth, bounded caps, "
                 "ungraceful reopen, full verification and continued writes passed\n";
}
