#include "database.h"
#include "axiom/write_batch.h"
#include "trl_map.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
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
void Require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
void Check(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
uint64_t Nanos(Clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}
void Store(uint64_t value, uint8_t* out) {
    for (unsigned i = 0; i < 8; ++i) out[7 - i] = static_cast<uint8_t>(value >> (i * 8));
}
uint64_t Load(const uint8_t* bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value = (value << 8) | bytes[i];
    return value;
}
Key Encode(size_t worker, uint64_t row) {
    Key key{};
    Store(worker, key.data());
    Store(row, key.data() + 8);
    return key;
}
void Value(const Key& key, uint64_t version, std::vector<uint8_t>& value) {
    Store(version, value.data());
    for (size_t i = 8; i < value.size(); ++i)
        value[i] = static_cast<uint8_t>(key[i % key.size()] ^ (version * 17 + i * 131));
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
    size_t workers = 4, rows = 16, value_bytes = 128;
    uint64_t rounds = 1024, memtable_mib = 64, cache_mib = 0;
};
Options Parse(int argc, char** argv) {
    Options options;
    const auto number = [](const std::string& text) {
        Require(!text.empty() && text.find_first_not_of("0123456789") == std::string::npos,
                "expected an unsigned decimal number");
        return std::stoull(text);
    };
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "every option requires a value");
        const std::string name = argv[i], value = argv[i + 1];
        if (name == "--db") options.path = value;
        else if (name == "--workers") options.workers = number(value);
        else if (name == "--rows") options.rows = number(value);
        else if (name == "--rounds") options.rounds = number(value);
        else if (name == "--value-bytes") options.value_bytes = number(value);
        else if (name == "--memtable-mib") options.memtable_mib = number(value);
        else if (name == "--cache-mib") options.cache_mib = number(value);
        else throw std::runtime_error("unknown option: " + name);
    }
    Require(!options.path.empty() && options.workers >= 1 && options.workers <= 32 &&
            options.rows >= 1 && options.rows <= 65536 && options.rounds <= 1000000 &&
            options.value_bytes >= 8 && options.value_bytes <= 16384 &&
            options.memtable_mib >= 8 * options.workers && options.memtable_mib <= 65536 &&
            options.cache_mib <= 65536, "invalid workload dimensions");
    Require(options.rows * (options.value_bytes + 32) <= (options.memtable_mib << 20) / 2,
            "batch payload exceeds one configured generation");
    return options;
}

// Each worker alternates between two disjoint row groups in one atomic
// Put/Delete batch. The model stores only the current version per worker.
void Build(axiom::WriteBatch& batch, size_t worker, uint64_t version, const Options& options,
           std::vector<uint8_t>& value, bool initial = false) {
    batch.Clear();
    const size_t first = (version % 2) * options.rows;
    for (size_t i = 0; i < options.rows; ++i) {
        const Key incoming = Encode(worker, first + i);
        Value(incoming, version, value);
        Check(batch.Put({incoming.data(), incoming.size()}, {value.data(), value.size()}));
        if (!initial) {
            const Key outgoing = Encode(worker, (1 - version % 2) * options.rows + i);
            Check(batch.Delete({outgoing.data(), outgoing.size()}));
        }
    }
}

void ScanWorker(axiom::Database& db, size_t worker, const Options& options,
                uint64_t expected_version = UINT64_MAX) {
    const Key start = Encode(worker, 0);
    axiom::Database::ScanBuffer scan;
    std::error_code error;
    Require(db.Scan(start.data(), start.size(), options.rows + 1, scan, error) && !error,
            "worker scan failed: " + error.message());
    size_t count = 0;
    uint64_t version = UINT64_MAX;
    std::vector<uint8_t> expected(options.value_bytes);
    for (size_t i = 0; i < scan.entries.size(); ++i) {
        Require(scan.entries[i].key_len == 16, "unexpected scan key length");
        if (Load(scan.Key(i)) != worker) break;
        Require(scan.entries[i].value_len == options.value_bytes, "unexpected scan value length");
        const uint64_t current = Load(scan.Value(i));
        if (count == 0) version = current;
        Require(current == version && version <= options.rounds,
                "scan observed mixed batch versions");
        const Key key = Encode(worker, (version % 2) * options.rows + count);
        Value(key, version, expected);
        Require(std::memcmp(key.data(), scan.Key(i), key.size()) == 0 &&
                std::memcmp(expected.data(), scan.Value(i), expected.size()) == 0,
                "scan observed partial batch keys or invalid bytes");
        ++count;
    }
    Require(count == options.rows && (expected_version == UINT64_MAX || version == expected_version),
            "scan omitted batch rows or returned the wrong committed version");
}
void Validate(axiom::Database& db, const Options& options, bool empty, const std::string& phase) {
    std::vector<uint8_t> actual, expected(options.value_bytes);
    for (size_t worker = 0; worker < options.workers; ++worker) {
        for (size_t row = 0; row < options.rows * 2; ++row) {
            const Key key = Encode(worker, row);
            std::error_code error;
            const bool found = db.Get(key.data(), key.size(), actual, error);
            const bool wanted = !empty && row / options.rows == options.rounds % 2;
            Require(!error && found == wanted, "point presence differs from the batch model");
            if (wanted) {
                Value(key, options.rounds, expected);
                Require(actual == expected, "point value differs from the batch model");
            }
        }
        if (!empty) ScanWorker(db, worker, options, options.rounds);
    }
    if (empty) {
        axiom::Database::ScanBuffer scan;
        std::error_code error;
        Require(db.Scan(nullptr, 0, 1, scan, error) && !error && scan.entries.empty(),
                "deleted database has visible rows");
    }
    Emit({{"event", "validation"}, {"phase", phase}, {"status", "PASS"},
          {"point_checks", options.workers * options.rows * 2},
          {"live_rows", empty ? 0 : options.workers * options.rows}});
}
struct Worker {
    Latency write, end_to_end;
    std::atomic<uint64_t> completed{0};
    std::exception_ptr failure;
};
void Measure(axiom::Database& db, const Options& options) {
    auto results = std::make_unique<Worker[]>(options.workers);
    Latency reads;
    std::exception_ptr reader_failure;
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::condition_variable condition;
    size_t ready = 0, finished = 0;
    bool start = false;
    std::vector<std::thread> threads;
    struct JoinOnExit {
        std::vector<std::thread>& threads;
        std::atomic<bool>& stop;
        std::mutex& mutex;
        std::condition_variable& condition;
        bool& start;
        ~JoinOnExit() {
            stop.store(true);
            {
                std::lock_guard<std::mutex> lock(mutex);
                start = true; condition.notify_all();
            }
            for (auto& thread : threads) if (thread.joinable()) thread.join();
        }
    } join_on_exit{threads, stop, mutex, condition, start};
    const auto join = [&] { for (auto& thread : threads) if (thread.joinable()) thread.join(); };
    const auto await_start = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        ++ready; condition.notify_all();
        condition.wait(lock, [&] { return start; });
    };
    try {
        threads.emplace_back([&] {
            await_start();
            try {
                size_t worker = 0;
                do {
                    const auto begin = Clock::now();
                    ScanWorker(db, worker, options);
                    reads.Add(Nanos(Clock::now() - begin));
                    worker = (worker + 1) % options.workers;
                } while (!stop.load(std::memory_order_acquire));
            } catch (...) { reader_failure = std::current_exception(); stop.store(true); }
        });
        for (size_t worker = 0; worker < options.workers; ++worker) {
            threads.emplace_back([&, worker] {
                await_start();
                try {
                    axiom::WriteBatch batch;
                    std::vector<uint8_t> value(options.value_bytes);
                    for (uint64_t version = 1; version <= options.rounds && !stop.load(); ++version) {
                        const auto begin = Clock::now();
                        Build(batch, worker, version, options, value);
                        const auto write_begin = Clock::now();
                        Check(db.Write(batch));
                        const auto end = Clock::now();
                        results[worker].write.Add(Nanos(end - write_begin));
                        results[worker].end_to_end.Add(Nanos(end - begin));
                        results[worker].completed.store(version, std::memory_order_relaxed);
                    }
                } catch (...) { results[worker].failure = std::current_exception(); stop.store(true); }
                std::lock_guard<std::mutex> lock(mutex);
                ++finished; condition.notify_all();
            });
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop.store(true); start = true; condition.notify_all();
        }
        join();
        throw;
    }
    std::unique_lock<std::mutex> lock(mutex);
    condition.wait(lock, [&] { return ready == options.workers + 1; });
    const auto begin = Clock::now();
    start = true; condition.notify_all();
    while (!condition.wait_for(lock, std::chrono::seconds(5), [&] { return finished == options.workers; })) {
        uint64_t count = 0;
        for (size_t i = 0; i < options.workers; ++i) count += results[i].completed.load();
        const double seconds = Nanos(Clock::now() - begin) / 1e9;
        Emit({{"event", "progress"}, {"completed_batches", count}, {"seconds", seconds},
              {"batches_s", count / seconds}});
    }
    const double seconds = Nanos(Clock::now() - begin) / 1e9;
    stop.store(true, std::memory_order_release);
    lock.unlock();
    join();
    if (reader_failure) std::rethrow_exception(reader_failure);
    Latency writes, end_to_end;
    for (size_t i = 0; i < options.workers; ++i) {
        if (results[i].failure) std::rethrow_exception(results[i].failure);
        Require(results[i].completed.load() == options.rounds, "incomplete batch writer");
        writes.Merge(results[i].write);
        end_to_end.Merge(results[i].end_to_end);
    }
    Require(reads.count != 0, "concurrent scanner did no work");
    const uint64_t operations = writes.count * options.rows * 2;
    Emit({{"event", "phase"}, {"phase", "atomic-replace"}, {"seconds", seconds},
          {"batches", writes.count}, {"record_operations", operations},
          {"batches_s", writes.count / seconds}, {"record_operations_s", operations / seconds},
          {"write", writes.Report()}, {"build_and_write", end_to_end.Report()},
          {"scan_and_validate", reads.Report()}, {"scanner_drain_seconds", Nanos(Clock::now() - begin) / 1e9 - seconds}});
}

template<class Function>
void Timed(const std::string& phase, Function function) {
    const auto begin = Clock::now();
    function();
    Emit({{"event", "maintenance"}, {"phase", phase}, {"seconds", Nanos(Clock::now() - begin) / 1e9}});
}
void Resources(axiom::Database& db, const std::string& phase) {
    const auto memory = db.GetTRLMap()->GetMemoryBreakdown();
    const auto fences = db.GetFenceMemory();
    const auto reads = db.GetReadStats();
    const auto scans = db.GetScanStats();
    const auto stalls = db.GetStallTotals();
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
        {"stall_timers_enabled", bool(AXIOM_INSTRUMENT)},
        {"immutable_wait_ns", stalls.immut_ns}, {"backpressure_wait_ns", stalls.bp_ns}};
    if (entries != 0 && memory.mig_flips_walk == 0) {
        report["routing_bpe_without_fences"] = 8.0 * bytes / entries;
        report["routing_bpe_with_fences"] = 8.0 * (bytes + fences.total) / entries;
    }
    Emit(std::move(report));
}
void Disk(const std::string& path, const std::string& phase) {
    uint64_t files = 0, apparent = 0, allocated = 0, sst_bytes = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
        if (!entry.is_regular_file()) continue;
        struct stat status{};
        Require(::stat(entry.path().c_str(), &status) == 0, "closed database stat failed");
        ++files; apparent += status.st_size; allocated += static_cast<uint64_t>(status.st_blocks) * 512;
        if (entry.path().extension() == ".sst") sst_bytes += status.st_size;
    }
    Emit({{"event", "disk_footprint"}, {"phase", phase}, {"files", files},
          {"apparent_bytes", apparent}, {"allocated_bytes", allocated}, {"sst_bytes", sst_bytes}});
}
} // namespace

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } engine_log;
    try {
        const Options options = Parse(argc, argv);
        Require(!std::filesystem::exists(options.path) && std::filesystem::create_directory(options.path),
                "a fresh nonexistent database directory is required");
        axiom::DatabaseConfig config;
        config.data_directory = options.path;
        config.disable_wal = true;
        config.size_tiered = true;
        config.rolling_bottom = true;
        config.num_memtables = std::min<size_t>(options.workers, 16);
        config.adaptive_memtable_shards = false;
        config.max_memtable_size = (options.memtable_mib << 20) / config.num_memtables / 2;
        config.memtable_pipeline_budget_bytes = options.memtable_mib << 20;
        config.memtable_expected_entry_bytes = 24 + options.value_bytes;
        config.page_cache_bytes = options.cache_mib << 20;
        config.num_flush_threads = 2;
        config.num_flush_sort_threads = 2;
        config.num_compaction_threads = 2;
        config.merge_partitions = 4;
        config.trlmap_bit_space_power = 16;
        config.trlmap_governor_fpr = 0.01;
        Emit({{"event", "config"}, {"driver", "batch-replace-v1"}, {"db", options.path},
              {"workers", options.workers}, {"rounds", options.rounds}, {"rows", options.rows},
              {"operations_per_batch", options.rows * 2}, {"value_bytes", options.value_bytes},
              {"key_bytes", 16}, {"wal", "off"}, {"record_format", config.record_format_version},
              {"memtable_bytes", options.memtable_mib << 20}, {"cache_bytes", options.cache_mib << 20},
              {"initial_shards", config.num_memtables}, {"flush_threads", config.num_flush_threads},
              {"adaptive_memtable_shards", config.adaptive_memtable_shards},
              {"flush_sort_threads", config.num_flush_sort_threads},
              {"compaction_threads", config.num_compaction_threads}, {"merge_partitions", config.merge_partitions},
              {"trlmap_initial_bit_space_power", config.trlmap_bit_space_power},
              {"trlmap_governor_fpr", config.trlmap_governor_fpr}, {"rolling_bottom", config.rolling_bottom},
              {"scanner_threads", 1}, {"crash_durability_tested", false},
              {"engine_timing_instrumentation", bool(AXIOM_INSTRUMENT)},
              {"worker_stats_bytes", options.workers * sizeof(Worker)}});
        std::unique_ptr<axiom::Database> db;
        Timed("open", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("fill", [&] {
            axiom::WriteBatch batch;
            std::vector<uint8_t> value(options.value_bytes);
            for (size_t worker = 0; worker < options.workers; ++worker) {
                Build(batch, worker, 0, options, value, true);
                Check(db->Write(batch));
            }
        });
        Timed("fill-flush", [&] { db->ForceFlush(); });
        Measure(*db, options);
        Timed("replace-flush", [&] { db->ForceFlush(); });
        Timed("replace-validate", [&] { Validate(*db, options, false, "replaced"); });
        Resources(*db, "replace-before-close");
        Timed("replace-close", [&] { db.reset(); });
        Disk(options.path, "replace-closed");
        Timed("replace-reopen", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("reopen-validate", [&] { Validate(*db, options, false, "reopened"); });
        Timed("delete-all", [&] {
            axiom::WriteBatch batch;
            for (size_t worker = 0; worker < options.workers; ++worker) {
                batch.Clear();
                for (size_t row = 0; row < options.rows * 2; ++row) {
                    const Key key = Encode(worker, row);
                    Check(batch.Delete({key.data(), key.size()}));
                }
                Check(db->Write(batch));
            }
        });
        Timed("empty-flush", [&] { db->ForceFlush(); });
        Timed("empty-validate", [&] { Validate(*db, options, true, "empty"); });
        Resources(*db, "empty-before-close");
        Timed("empty-close", [&] { db.reset(); });
        Disk(options.path, "empty-closed");
        Timed("empty-reopen", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("empty-reopen-validate", [&] { Validate(*db, options, true, "empty-reopened"); });
        Timed("final-close", [&] { db.reset(); });
        Disk(options.path, "final-closed");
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
