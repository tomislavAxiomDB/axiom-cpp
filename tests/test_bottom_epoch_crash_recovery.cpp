#include "database.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static bool JoinedAndRetained(const Database& db) {
        if (!db.shutdown_complete_.load(std::memory_order_acquire) ||
            !db.trl_map_ || db.shutdown_io_.error() != 0 ||
            db.in_flight_compactions_.load() != 0 ||
            db.active_compaction_work_.load() != 0 ||
            db.in_flight_flushes_.load() != 0 ||
            db.compaction_executor_->route_pipeline()->pending_tasks() != 0 ||
            db.shutdown_io_.retrying_requests() != 0) return false;
        for (const auto& worker : db.compaction_threads_) if (worker.joinable()) return false;
        for (const auto& worker : db.flush_threads_) if (worker.joinable()) return false;
        const auto memory = db.GetRouteTransientMemoryStats();
        return memory.map_debt_reserved_live_bytes == 0 ||
            (db.RoutingStateRequiresReopen() && !db.terminal_compaction_memory_.empty() &&
             db.memtable_budget_->GetSnapshot().workspace_reserved_bytes >=
                 memory.map_debt_reserved_live_bytes);
    }
    static bool RetireAfterObservers(Database& db) {
        if (!JoinedAndRetained(db)) return false;
        // The raw map observer has left. Exercise the production destructor's
        // exact retirement helper, retaining the ledger to inspect all charges.
        db.RetireTerminalRouting();
        const auto memory = db.GetRouteTransientMemoryStats();
        return !db.trl_map_ && db.terminal_compaction_memory_.empty() &&
            db.memtable_budget_->GetSnapshot().workspace_reserved_bytes == 0 &&
            memory.scratch_reserved_live_bytes == 0 &&
            memory.map_debt_reserved_live_bytes == 0 &&
            memory.map_transient_reserved_live_bytes == 0 &&
            memory.gate_reserved_live_bytes == 0;
    }
};
}  // namespace axiom

namespace {

constexpr uint64_t kBaselineBase = 400000000;
constexpr uint64_t kBaselineCount = 1500000;
constexpr uint64_t kCrashBase = 800000000;
constexpr uint64_t kCrashCount = 3000000;
// Streaming admission coalesces a complete batch before starting a mutation.
// With this fixture's 8 MiB route workspace, each of 16 hash domains needs
// roughly 150K records, so the old sub-million-key cohorts could only drain
// after their producers finished. Reach the next 8-way (~7.4M-key) cohort:
// full batches then become eligible well before its output body completes.
// This is only an insertion ceiling: the child still must exit from the
// production crash guard after a real batch while a producer remains active.
constexpr uint64_t kStreamingCrashCount = 12000000;
constexpr uint64_t kContinuationBase = 1200000000;
constexpr uint64_t kContinuationCount = 250000;

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

uint64_t FnvHash(uint64_t value) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= value & 0xffu;
        hash *= UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}

std::array<uint8_t, 8> MakeKey(uint64_t logical_key) {
    return Encode(FnvHash(logical_key));
}

std::array<uint8_t, 134> MakeValue(uint64_t key) {
    std::array<uint8_t, 134> value{};
    const uint32_t name_len = 6;
    const uint32_t payload_len = 120;
    std::memcpy(value.data(), &name_len, sizeof(name_len));
    std::memcpy(value.data() + 4, "field0", name_len);
    std::memcpy(value.data() + 10, &payload_len, sizeof(payload_len));
    uint64_t state = key ^ UINT64_C(0x9e3779b97f4a7c15);
    for (size_t i = 14; i < value.size(); ++i) {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        value[i] = static_cast<uint8_t>(state);
    }
    return value;
}

axiom::DatabaseConfig TestConfig(const std::filesystem::path& data_dir) {
    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    config.size_tiered = true;
    config.rolling_bottom = std::getenv("AXIOM_TEST_ROLLING_BOTTOM") != nullptr;
    config.disable_wal = true;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    config.k_l0 = 8;
    config.k_general = 8;
    config.l0_max_generations = 4;
    config.num_memtables = 8;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 48u << 20;
    config.resident_pipeline_budget_bytes = 96u << 20;
    config.memtable_expected_entry_bytes = 128;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 4;
    config.num_flush_sort_threads = 4;
    config.num_compaction_threads = 4;
    config.merge_partitions = 2;
    config.trlmap_bit_space_power = 14;
    config.trlmap_lookahead_bits = 19;
    config.trlmap_governor_fpr = 0.05;
    config.trlmap_widen_poll_ms = 1;
    config.chunk_num_pages = 1;
    config.malloc_trim_interval_ms = 0;
    return config;
}

bool PutRange(axiom::Database& db, uint64_t base, uint64_t count) {
    std::atomic<uint64_t> next{0};
    std::atomic<bool> failed{false};
    std::vector<std::thread> writers;
    for (size_t writer = 0; writer < 8; ++writer) {
        writers.emplace_back([&] {
            while (!failed.load(std::memory_order_relaxed)) {
                const uint64_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= count) return;
                const uint64_t logical_key = base + index;
                const auto key = MakeKey(logical_key);
                const auto value = MakeValue(logical_key);
                if (const std::error_code ec = db.Put(
                        key.data(), key.size(), value.data(), value.size())) {
                    std::cerr << "Put failed at logical key " << logical_key
                              << ": " << ec.message() << '\n';
                    failed.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    for (std::thread& writer : writers) writer.join();
    return !failed.load(std::memory_order_relaxed);
}

bool CheckOne(axiom::Database& db, uint64_t logical_key) {
    const auto key = MakeKey(logical_key);
    const auto expected = MakeValue(logical_key);
    std::vector<uint8_t> value;
    std::error_code ec;
    if (!db.Get(key.data(), key.size(), value, ec) || ec ||
        value.size() != expected.size() ||
        std::memcmp(value.data(), expected.data(), expected.size()) != 0) {
        std::cerr << "durable key validation failed: key=" << logical_key
                  << " ec=" << ec.message() << " bytes=" << value.size()
                  << " probe={" << db.DebugProbeKey(key.data(), key.size())
                  << "}\n";
        return false;
    }
    return true;
}

bool CheckRangeSample(axiom::Database& db, uint64_t base, uint64_t count,
                      uint64_t seed) {
    if (!CheckOne(db, base) || !CheckOne(db, base + count - 1)) return false;
    std::mt19937_64 rng(seed);
    for (size_t sample = 0; sample < 8192; ++sample) {
        if (!CheckOne(db, base + rng() % count)) return false;
    }
    return true;
}

size_t CountBottomEpochScratch(const std::filesystem::path& data_dir) {
    size_t count = 0;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(data_dir, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        if (name.find("-bottom-epoch-") == std::string::npos) continue;
        if (it->path().extension() == ".hash" ||
            it->path().extension() == ".mask" ||
            it->path().extension() == ".route")
            ++count;
    }
    return count;
}

int CrashChild(const std::filesystem::path& data_dir, bool ram_finish = false) {
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    const bool stream_routes = streaming && std::strcmp(streaming, "1") == 0;
    ::setenv(ram_finish ? "AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH" : stream_routes
                 ? "AXIOM_CRASH_AFTER_STREAM_ROUTE_BATCH"
                 : "AXIOM_CRASH_AFTER_BOTTOM_SOURCE_DOMAIN_RETIREMENTS", "1", 1);
    auto config = TestConfig(data_dir);
    if (stream_routes && !ram_finish) {
        // Force queued ranges on this small fixture, without a benchmark-only
        // production knob or a multi-gigabyte test load. The64 ordinals retain
        // distinct frontier/page namespaces; the database executor still caps
        // live bodies (16 on the32-context test host). Use the normal uncapped
        // resident mode so the tiny test workspace does not coarsen P back to
        // a few ranges. Recovery/baseline creation keep the original config.
        config.merge_partitions = 64;
        config.resident_pipeline_budget_bytes = 0;
    }
    axiom::Database db(config);
    if (!PutRange(db, kCrashBase,
                  stream_routes && !ram_finish ? kStreamingCrashCount : kCrashCount)) return 2;
    db.Shutdown();
    std::cerr << (ram_finish
        ? "streaming compaction did not finish a RAM-terminal route batch\n"
        : stream_routes
        ? "streaming compaction did not finish a batch with active producers\n"
        : "bottom fold did not retire a source hash domain\n");
    return 3;
}

}  // namespace

int main(int argc, char** argv) {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);

    if (argc == 3 && std::string(argv[1]) == "--crash-child")
        return CrashChild(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--finish-crash-child")
        return CrashChild(argv[2], true);

    const bool rolling = argc == 2 &&
        (std::string(argv[1]) == "--rolling-streaming" ||
         std::string(argv[1]) == "--rolling-finish");
    if (rolling) ::setenv("AXIOM_TEST_ROLLING_BOTTOM", "1", 1);
    const bool ram_finish = argc == 2 &&
        (std::string(argv[1]) == "--streaming-finish" ||
         std::string(argv[1]) == "--rolling-finish");
    const bool streaming = ram_finish ||
        rolling || (argc == 2 && std::string(argv[1]) == "--streaming");
    ::setenv("AXIOM_ROUTE_STREAMING", streaming ? "1" : "0", 1);

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-bottom-epoch-crash-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{data_dir};
    std::error_code ec;
    std::filesystem::remove_all(data_dir, ec);

    {
        axiom::Database db(TestConfig(data_dir));
        if (!PutRange(db, kBaselineBase, kBaselineCount)) return 1;
        // Shutdown joins workers while preserving the raw observer's map.
        // Canceled published routes remain physically owned and charged until
        // that observer leaves and destruction retires the routing map.
        auto* const observed_map = db.GetTRLMap();
        db.Shutdown();
        const auto route_memory = db.GetRouteTransientMemoryStats();
        if (db.GetTRLMap() != observed_map ||
            !axiom::ShutdownTestPeer::JoinedAndRetained(db) ||
            route_memory.scratch_reserved_live_bytes != 0 ||
            route_memory.map_transient_reserved_live_bytes != 0 ||
            route_memory.gate_reserved_live_bytes != route_memory.map_debt_reserved_live_bytes ||
            route_memory.scratch_reserved_peak_bytes == 0 ||
            route_memory.gate_reserved_peak_bytes <
                route_memory.scratch_reserved_peak_bytes) {
            std::cerr << "route transient ledger failed to drain/account: "
                      << "scratch-live="
                      << route_memory.scratch_reserved_live_bytes
                      << " scratch-peak="
                      << route_memory.scratch_reserved_peak_bytes
                      << " map-debt-live="
                      << route_memory.map_debt_reserved_live_bytes
                      << " map-transient-live="
                      << route_memory.map_transient_reserved_live_bytes
                      << " gate-live="
                      << route_memory.gate_reserved_live_bytes
                      << " gate-peak="
                      << route_memory.gate_reserved_peak_bytes << '\n';
            return 1;
        }
        if (!axiom::ShutdownTestPeer::RetireAfterObservers(db)) {
            std::cerr << "route or workspace charges survived physical routing retirement\n";
            return 1;
        }
    }

    const pid_t child = ::fork();
    if (child < 0) {
        std::cerr << "fork failed\n";
        return 1;
    }
    if (child == 0) {
        ::execl("/proc/self/exe", "/proc/self/exe",
                ram_finish ? "--finish-crash-child" : "--crash-child",
                data_dir.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    if (::waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
        WEXITSTATUS(status) != (ram_finish ? 88 : streaming ? 87 : 86)) {
        std::cerr << "crash child did not exit after source-domain retirement: "
                     "status="
                  << status << '\n';
        return 1;
    }

    const size_t abandoned_scratch = CountBottomEpochScratch(data_dir);
    if (abandoned_scratch == 0) {
        std::cerr << "injected crash left no bottom-epoch scratch to reclaim\n";
        return 1;
    }

    {
        axiom::Database db(TestConfig(data_dir));
        if (!CheckRangeSample(db, kBaselineBase, kBaselineCount,
                              UINT64_C(0xc12a5)))
            return 1;
        db.Shutdown();
    }
    if (const size_t remaining = CountBottomEpochScratch(data_dir);
        remaining != 0) {
        std::cerr << "reopen left " << remaining
                  << " bottom-epoch scratch files\n";
        return 1;
    }

    {
        axiom::Database db(TestConfig(data_dir));
        if (!PutRange(db, kContinuationBase, kContinuationCount)) return 1;
        db.Shutdown();
    }
    {
        axiom::Database db(TestConfig(data_dir));
        if (!CheckRangeSample(db, kBaselineBase, kBaselineCount,
                              UINT64_C(0xb453)) ||
            !CheckRangeSample(db, kContinuationBase, kContinuationCount,
                              UINT64_C(0xc0171)))
            return 1;
        db.Shutdown();
    }

    std::cout << "bottom epoch crash recovery test passed: reclaimed-scratch="
              << abandoned_scratch << '\n';
    return 0;
}
