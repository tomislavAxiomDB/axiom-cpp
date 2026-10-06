#include "database.h"
#include "compaction.h"
#include "heap_accounting.h"
#include "trl_map.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <sys/stat.h>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Key = std::array<uint8_t, 16>;
std::ostream output(std::cout.rdbuf());
void Emit(Json row) { output << row.dump() << std::endl; }
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Check(axiom::Status status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
uint64_t Ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
Key Encode(uint64_t group, uint64_t row) {
    Key key{};
    for (unsigned i = 0; i < 8; ++i) {
        key[7 - i] = static_cast<uint8_t>(group >> (8 * i));
        key[15 - i] = static_cast<uint8_t>(row >> (8 * i));
    }
    return key;
}
axiom::Slice Slice(const Key& key) { return {key.data(), key.size()}; }
void Value(const Key& key, std::vector<uint8_t>& value) {
    for (size_t i = 0; i < value.size(); ++i)
        value[i] = static_cast<uint8_t>(key[i % key.size()] ^ (i * 131 + 17));
}
struct Latency {
    std::array<uint64_t, 64 * 32> bins{};
    uint64_t count = 0, maximum = 0;
    long double total = 0;
    void Add(uint64_t ns) {
        ++count; total += ns; maximum = std::max(maximum, ns);
        const uint64_t n = std::max<uint64_t>(ns, 1);
        const unsigned exponent = 63u - __builtin_clzll(n);
        const uint64_t base = uint64_t{1} << exponent;
        ++bins[exponent * 32u + static_cast<size_t>((__uint128_t{n - base} * 32) / base)];
    }
    void Merge(const Latency& other) {
        count += other.count; total += other.total; maximum = std::max(maximum, other.maximum);
        for (size_t i = 0; i < bins.size(); ++i) bins[i] += other.bins[i];
    }
    Json Report() const {
        if (!count) return {{"count", 0}};
        const uint64_t rank = static_cast<uint64_t>((__uint128_t{count} * 99 + 99) / 100);
        uint64_t seen = 0, upper = 0;
        for (size_t i = 0; i < bins.size(); ++i) {
            seen += bins[i];
            if (seen < rank) continue;
            const __uint128_t base = __uint128_t{1} << (i / 32);
            upper = static_cast<uint64_t>(std::min<__uint128_t>(
                base + ((i % 32 + 1) * base + 31) / 32 - 1, UINT64_MAX));
            break;
        }
        return {{"count", count}, {"mean_us", static_cast<double>(total / count / 1000)},
                {"max_us", maximum / 1000.0}, {"p99_upper_us", upper / 1000.0}};
    }
};
struct Options {
    std::string path;
    uint64_t records = 1000000, width = 10000, memtable_mib = 64;
    size_t groups = 4, value_bytes = 128;
    uint64_t Count(size_t group) const { return records / groups + (group < records % groups); }
};
Options Parse(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "every option requires a value");
        const std::string name = argv[i], value = argv[i + 1];
        if (name == "--db") { options.path = value; continue; }
        Require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
                "expected unsigned decimal argument");
        const auto number = std::stoull(value);
        if (name == "--records") options.records = number;
        else if (name == "--groups") options.groups = number;
        else if (name == "--width") options.width = number;
        else if (name == "--value-bytes") options.value_bytes = number;
        else if (name == "--memtable-mib") options.memtable_mib = number;
        else throw std::runtime_error("unknown option: " + name);
    }
    Require(!options.path.empty() && options.groups >= 1 && options.groups <= 32 &&
            options.records >= options.groups && options.records <= 1000000000 &&
            options.width >= 1 && options.width <= 1000000000 &&
            options.value_bytes <= 16384 && options.memtable_mib >= options.groups * 8 &&
            options.memtable_mib <= 65536, "invalid workload dimensions");
    return options;
}

void Measure(axiom::Database& db, const Options& options, bool deleting) {
    std::atomic<bool> start{false};
    std::atomic<size_t> ready{0};
    std::atomic<uint64_t> completed{0};
    struct Result { Latency latency; uint64_t finished_ns = 0; };
    std::vector<std::future<Result>> jobs;
    jobs.reserve(options.groups);
    // If a launch throws, release already-launched workers before their future
    // destructors join. Every worker owns only a value buffer and histogram.
    struct StartOnExit {
        std::atomic<bool>& start;
        ~StartOnExit() { start.store(true, std::memory_order_release); }
    } release{start};
    for (size_t group = 0; group < options.groups; ++group) {
        jobs.push_back(std::async(std::launch::async, [&, group] {
            Result result;
            ++ready;
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            std::vector<uint8_t> value(options.value_bytes);
            const uint64_t count = options.Count(group);
            for (uint64_t row = 0; row < count;) {
                const Key key = Encode(group, row);
                const uint64_t end_row = deleting ? std::min(count, row + options.width) : row + 1;
                const Key end = Encode(group, end_row);
                if (!deleting) Value(key, value);
                const uint64_t begin = Ns();
                Check(deleting ? db.DeleteRange(Slice(key), Slice(end))
                               : db.Put({}, Slice(key), {value.data(), value.size()}));
                result.latency.Add(Ns() - begin);
                ++completed;
                row = end_row;
            }
            result.finished_ns = Ns();
            return result;
        }));
    }
    while (ready.load() != options.groups) std::this_thread::yield();
    const uint64_t begin = Ns();
    start.store(true, std::memory_order_release);
    Latency combined;
    uint64_t finished = begin;
    for (auto& job : jobs) {
        while (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            Emit({{"event", "progress"}, {"phase", deleting ? "range-delete" : "fill"},
                  {"completed_calls", completed.load()}, {"seconds", (Ns() - begin) / 1e9}});
        const auto result = job.get();
        combined.Merge(result.latency);
        finished = std::max(finished, result.finished_ns);
    }
    const double seconds = (finished - begin) / 1e9;
    Emit({{"event", "phase"}, {"phase", deleting ? "range-delete" : "fill"},
          {"seconds", seconds}, {"calls", combined.count}, {"calls_s", combined.count / seconds},
          {"logical_keys", options.records}, {"logical_keys_s", options.records / seconds},
          {"latency", combined.Report()}});
}

enum class State { Filled, Empty, Reused };
void Validate(axiom::Database& db, const Options& options, State state, const char* phase) {
    std::vector<uint8_t> actual, expected(options.value_bytes);
    uint64_t live = 0;
    for (size_t group = 0; group < options.groups; ++group) {
        for (uint64_t row = 0; row < options.Count(group); ++row) {
            const Key key = Encode(group, row);
            const bool present = state == State::Filled || (state == State::Reused && row == 0);
            std::error_code error;
            const bool found = db.Get(key.data(), key.size(), actual, error);
            Require(!error && found == present, "point presence differs from range model");
            if (found) {
                if (state == State::Filled) { Value(key, expected); Require(actual == expected, "wrong point bytes"); }
                else Require(actual.empty(), "reused key must have an empty value");
                ++live;
            }
        }
    }
    size_t group = 0;
    uint64_t row = 0, scanned = 0;
    Key start = Encode(0, 0);
    for (;;) {
        std::vector<axiom::Database::ScanRecord> rows;
        std::error_code error;
        Require(db.Scan(start.data(), start.size(), 1024, rows, error) && !error, "range model scan failed");
        for (const auto& record : rows) {
            Require(state != State::Empty && group < options.groups, "scan returned an extra key");
            const Key key = Encode(group, row);
            Require(record.key.size() == key.size() &&
                    std::equal(key.begin(), key.end(), record.key.begin()), "scan ordering or key mismatch");
            if (state == State::Filled) { Value(key, expected); Require(record.value == expected, "scan value mismatch"); }
            else Require(record.value.empty(), "reused scan value is not empty");
            ++scanned;
            start = Encode(group, row + 1);
            if (state == State::Reused || ++row == options.Count(group)) { ++group; row = 0; }
        }
        if (rows.size() < 1024) break;
    }
    Require(scanned == live, "incomplete range model scan");
    Emit({{"event", "validation"}, {"phase", phase}, {"status", "PASS"},
          {"point_checks", options.records}, {"live_rows", live}, {"scan_rows", scanned}});
}

template<class Function>
void Timed(const char* phase, Function function) {
    const auto begin = Ns();
    function();
    Emit({{"event", "maintenance"}, {"phase", phase}, {"seconds", (Ns() - begin) / 1e9}});
}
void Resources(axiom::Database& db, const char* phase) {
    const auto memory = db.GetTRLMap()->GetMemoryBreakdown();
    const auto fences = db.GetFenceMemory();
    const auto reads = db.GetReadStats();
    const auto scans = db.GetScanStats();
    const auto ranges = axiom::GetRangeDeletionStats();
    const auto heap = axiom::GetTrackedHeapSnapshot();
    const auto& resident = heap.Get(axiom::TrackedHeapTag::kRangeTombstones);
    const auto& workspace = heap.Get(axiom::TrackedHeapTag::kRangeTombstoneIo);
    const uint64_t bytes = memory.buffer_cap_bytes + memory.table_bytes +
        memory.seg_slack_bytes + memory.lock_bytes;
    const uint64_t entries = memory.entries - std::min(memory.entries, memory.duplicate_entries);
    Json report = {{"event", "resources"}, {"phase", phase},
        {"routing_bytes_without_fences", bytes}, {"fence_bytes", fences.total},
        {"physical_route_entries", memory.entries}, {"duplicate_route_entries", memory.duplicate_entries},
        {"migration_flips_during_walk", memory.mig_flips_walk}, {"migration_active", memory.migrating},
        {"gets", reads.gets}, {"bucket_probes", reads.bucket_probes}, {"false_probes", reads.probe_fp},
        {"stale_probes", reads.probe_stale}, {"get_and_scan_page_reads", reads.page_reads},
        {"scans", scans.scans}, {"scan_pages_read", scans.pages_read},
        {"scan_runs_consulted", scans.runs_consulted},
        {"range_heap_requested_bytes", resident.current_requested_bytes},
        {"range_heap_peak_requested_bytes", resident.peak_requested_bytes},
        {"range_io_requested_bytes", workspace.current_requested_bytes},
        {"range_io_peak_requested_bytes", workspace.peak_requested_bytes},
        {"process_whole_run_jobs", ranges.whole_run_jobs}, {"process_whole_runs", ranges.whole_runs},
        {"process_merge_pages_skipped", ranges.merge_pages_skipped},
        {"process_boundary_records_read", ranges.boundary_records_read},
        {"process_routes_retired", ranges.routes_retired}};
    if (entries && memory.mig_flips_walk == 0)
        report["routing_bpe_without_fences"] = 8.0 * bytes / entries;
    Emit(std::move(report));
}
void Disk(const std::string& path, const char* phase) {
    uint64_t files = 0, apparent = 0, allocated = 0, ssts = 0, ranges = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
        if (!entry.is_regular_file()) continue;
        struct stat status{};
        Require(::stat(entry.path().c_str(), &status) == 0, "closed database stat failed");
        ++files; apparent += status.st_size; allocated += static_cast<uint64_t>(status.st_blocks) * 512;
        if (entry.path().extension() == ".sst") ssts += status.st_size;
        if (entry.path().filename().string().find(".rdel-") != std::string::npos) ranges += status.st_size;
    }
    Emit({{"event", "disk_footprint"}, {"phase", phase}, {"files", files},
          {"apparent_bytes", apparent}, {"allocated_bytes", allocated},
          {"sst_bytes", ssts}, {"range_sidecar_bytes", ranges}});
}
} // namespace

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } engine_log;
    try {
        const auto options = Parse(argc, argv);
        Require(!std::filesystem::exists(options.path) && std::filesystem::create_directory(options.path),
                "a fresh nonexistent database directory is required");
        axiom::DatabaseConfig config;
        config.data_directory = options.path;
        config.disable_wal = true;
        config.size_tiered = true;
        config.rolling_bottom = true;
        config.num_memtables = std::min<size_t>(options.groups, 16);
        config.adaptive_memtable_shards = false;
        config.max_memtable_size = (options.memtable_mib << 20) / config.num_memtables / 2;
        config.memtable_pipeline_budget_bytes = options.memtable_mib << 20;
        config.memtable_expected_entry_bytes = 24 + options.value_bytes;
        config.page_cache_bytes = 0;
        config.num_flush_threads = 2;
        config.num_flush_sort_threads = 2;
        config.num_compaction_threads = 2;
        config.merge_partitions = 4;
        config.trlmap_bit_space_power = 16;
        config.trlmap_governor_fpr = 0.01;
        uint64_t calls = 0;
        for (size_t group = 0; group < options.groups; ++group)
            calls += (options.Count(group) + options.width - 1) / options.width;
        Emit({{"event", "config"}, {"driver", "range-delete-v1"}, {"db", options.path},
              {"records", options.records}, {"groups", options.groups}, {"width", options.width},
              {"range_calls", calls}, {"value_bytes", options.value_bytes}, {"key_bytes", 16},
              {"wal", "off"}, {"cache_bytes", 0}, {"record_format", config.record_format_version},
              {"memtable_bytes", options.memtable_mib << 20}, {"initial_shards", config.num_memtables},
              {"flush_threads", config.num_flush_threads}, {"flush_sort_threads", config.num_flush_sort_threads},
              {"compaction_threads", config.num_compaction_threads}, {"merge_partitions", config.merge_partitions},
              {"adaptive_memtable_shards", false}, {"rolling_bottom", true},
              {"trlmap_initial_bit_space_power", config.trlmap_bit_space_power},
              {"trlmap_governor_fpr", config.trlmap_governor_fpr},
              {"crash_durability_tested", false}, {"engine_timing_instrumentation", bool(AXIOM_INSTRUMENT)},
              {"worker_histogram_bytes", options.groups * sizeof(Latency)}});
        std::unique_ptr<axiom::Database> db;
        const auto open = [&] { db = std::make_unique<axiom::Database>(config); };
        const auto close = [&] { db.reset(); };
        Timed("open", open);
        Measure(*db, options, false);
        Timed("fill-flush", [&] { db->ForceFlush(); });
        Timed("fill-validate", [&] { Validate(*db, options, State::Filled, "filled"); });
        Resources(*db, "filled");
        Timed("fill-close", close);
        Disk(options.path, "filled");
        Timed("fill-reopen", open);
        Measure(*db, options, true);
        Timed("delete-flush", [&] { db->ForceFlush(); });
        Timed("delete-validate", [&] { Validate(*db, options, State::Empty, "empty"); });
        Resources(*db, "empty");
        Timed("delete-close", close);
        Disk(options.path, "empty");
        Timed("delete-reopen", open);
        Timed("empty-reopen-validate", [&] { Validate(*db, options, State::Empty, "empty-reopened"); });
        Timed("reuse", [&] {
            for (size_t group = 0; group < options.groups; ++group) {
                const Key key = Encode(group, 0);
                Check(db->Put({}, Slice(key), {}));
            }
        });
        Timed("reuse-flush", [&] { db->ForceFlush(); });
        Timed("reuse-validate", [&] { Validate(*db, options, State::Reused, "reused"); });
        Resources(*db, "reused");
        Timed("reuse-close", close);
        Disk(options.path, "reused");
        Timed("reuse-reopen", open);
        Timed("reuse-reopen-validate", [&] { Validate(*db, options, State::Reused, "reuse-reopened"); });
        Timed("final-close", close);
        Disk(options.path, "final");
        rusage usage{};
        Require(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage failed");
        Emit({{"event", "complete"}, {"status", "PASS"}, {"retained_database", options.path},
              {"max_rss_kib", usage.ru_maxrss}, {"user_cpu_seconds", usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6},
              {"system_cpu_seconds", usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6},
              {"process_fs_input_blocks", usage.ru_inblock}, {"process_fs_output_blocks", usage.ru_oublock}});
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}});
        return 1;
    }
}
