#include "database.h"
#include "trl_map.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <sys/stat.h>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Key = std::array<uint8_t, 16>;
constexpr uint64_t MiB = 1u << 20;
// Keep a dedicated structured-output stream: the existing engine also writes
// startup diagnostics through std::cout, which main redirects to stderr.
std::ostream structured_output(std::cout.rdbuf());
uint64_t Nanos(Clock::duration value) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(value).count();
}
void Emit(Json value) { structured_output << value.dump() << std::endl; }
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Check(std::error_code error) {
    if (error) throw std::system_error(error);
}
Key EncodeKey(uint64_t worker, uint64_t ordinal) {
    Key key{};
    for (unsigned i = 0; i < 8; ++i) {
        key[7 - i] = static_cast<uint8_t>(worker >> (i * 8));
        key[15 - i] = static_cast<uint8_t>(ordinal >> (i * 8));
    }
    return key;
}
void MakeValue(const Key& key, std::vector<uint8_t>& value) {
    for (size_t i = 0; i < value.size(); ++i)
        value[i] = static_cast<uint8_t>(key[i % key.size()] ^ (i * 131u + 17u));
}
uint64_t Share(uint64_t total, size_t worker, size_t workers) {
    return total / workers + static_cast<uint64_t>(worker < total % workers);
}

// 32 sub-buckets per power of two, independent of operation count. Report the
// upper edge explicitly; these are not exact HDR percentile measurements.
struct Latency {
    std::array<uint64_t, 64 * 32> buckets{};
    uint64_t count = 0, maximum = 0;
    long double total = 0;
    void Add(uint64_t ns) {
        ++count;
        maximum = std::max(maximum, ns);
        total += ns;
        const uint64_t nonzero = std::max<uint64_t>(ns, 1);
        const unsigned exponent = 63u - __builtin_clzll(nonzero);
        const uint64_t base = uint64_t{1} << exponent;
        const size_t part = static_cast<size_t>(
            (static_cast<__uint128_t>(nonzero - base) * 32u) / base);
        ++buckets[exponent * 32u + part];
    }
    void Merge(const Latency& other) {
        count += other.count;
        maximum = std::max(maximum, other.maximum);
        total += other.total;
        for (size_t i = 0; i < buckets.size(); ++i) buckets[i] += other.buckets[i];
    }
    Json Report() const {
        if (count == 0) return {{"count", 0}};
        const uint64_t rank = static_cast<uint64_t>(
            (static_cast<__uint128_t>(count) * 99u + 99u) / 100u);
        uint64_t seen = 0, upper = 0;
        for (size_t i = 0; i < buckets.size(); ++i) {
            seen += buckets[i];
            if (seen < rank) continue;
            const __uint128_t base = __uint128_t{1} << (i / 32u);
            const __uint128_t edge = base + ((i % 32u + 1u) * base + 31u) / 32u - 1u;
            upper = static_cast<uint64_t>(std::min<__uint128_t>(edge, UINT64_MAX));
            break;
        }
        return {{"count", count}, {"mean_us", static_cast<double>(total / count / 1000)},
                {"max_us", maximum / 1000.0}, {"p99_upper_us", upper / 1000.0}};
    }
};
struct Worker {
    Latency put, erase, cycle, read;
    std::atomic<uint64_t> completed{0};
    std::exception_ptr failure;
};
struct Options {
    std::string path;
    uint64_t records = 1000000, cycles = 4000000;
    size_t threads = 4, value_bytes = 128;
    uint64_t memtable_bytes = 64 * MiB, cache_bytes = 0;
    bool wal = false, wal_set = false;
};
Options Parse(int argc, char** argv) {
    Options options;
    const auto number = [](const std::string& value) {
        Require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
                "expected an unsigned decimal integer");
        return std::stoull(value);
    };
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "every option needs a value");
        const std::string name = argv[i], value = argv[i + 1];
        if (name == "--db") options.path = value;
        else if (name == "--records") options.records = number(value);
        else if (name == "--cycles") options.cycles = number(value);
        else if (name == "--threads") options.threads = number(value);
        else if (name == "--value-bytes") options.value_bytes = number(value);
        else if (name == "--memtable-mib") {
            const uint64_t mib = number(value);
            Require(mib <= 65536, "memtable budget exceeds 64 GiB");
            options.memtable_bytes = mib * MiB;
        } else if (name == "--cache-mib") {
            const uint64_t mib = number(value);
            Require(mib <= 65536, "cache budget exceeds 64 GiB");
            options.cache_bytes = mib * MiB;
        } else if (name == "--wal") {
            Require(value == "on" || value == "off", "--wal must be on or off");
            options.wal = value == "on";
            options.wal_set = true;
        } else throw std::runtime_error("unknown option: " + name);
    }
    Require(!options.path.empty() && options.wal_set, "--db and --wal are required");
    Require(options.threads >= 1 && options.threads <= 96, "threads must be in 1..96");
    Require(options.records >= options.threads && options.records <= 1000000000000ULL &&
            options.cycles <= 1000000000000ULL, "invalid record or cycle count");
    Require(options.value_bytes <= MiB, "value size exceeds 1 MiB");
    Require(options.memtable_bytes >= 8 * MiB * std::min<size_t>(options.threads, 16),
            "memtable budget needs at least 8 MiB per initial shard");
    return options;
}

template<class Function>
void Phase(const std::string& name, size_t workers, Function function) {
    const auto results = std::make_unique<Worker[]>(workers);
    std::mutex mutex;
    std::condition_variable condition;
    size_t ready = 0, finished = 0;
    bool start = false;
    std::atomic<bool> cancel{false};
    std::vector<std::thread> threads;
    threads.reserve(workers);
    struct JoinOnExit {
        std::vector<std::thread>& threads;
        ~JoinOnExit() { for (auto& thread : threads) if (thread.joinable()) thread.join(); }
    } join_on_exit{threads};
    const auto join = [&] { for (auto& thread : threads) if (thread.joinable()) thread.join(); };
    try {
        for (size_t i = 0; i < workers; ++i) {
            threads.emplace_back([&, i] {
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    ++ready;
                    condition.notify_all();
                    condition.wait(lock, [&] { return start; });
                }
                try { if (!cancel.load()) function(i, results[i], cancel); }
                catch (...) { results[i].failure = std::current_exception(); cancel.store(true); }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++finished;
                    condition.notify_all();
                }
            });
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            cancel.store(true);
            start = true;
            condition.notify_all();
        }
        join();
        throw;
    }
    std::unique_lock<std::mutex> lock(mutex);
    condition.wait(lock, [&] { return ready == workers; });
    const auto begin = Clock::now();
    start = true;
    condition.notify_all();
    while (!condition.wait_for(lock, std::chrono::seconds(5), [&] { return finished == workers; })) {
        uint64_t completed = 0;
        for (size_t i = 0; i < workers; ++i) completed += results[i].completed.load();
        const double seconds = Nanos(Clock::now() - begin) / 1e9;
        Emit({{"event", "progress"}, {"phase", name}, {"completed", completed},
              {"seconds", seconds}, {"logical_ops_s", completed / seconds}});
    }
    const double seconds = Nanos(Clock::now() - begin) / 1e9;
    lock.unlock();
    join();
    Latency puts, deletes, cycles, reads;
    uint64_t completed = 0;
    for (size_t i = 0; i < workers; ++i) {
        if (results[i].failure) std::rethrow_exception(results[i].failure);
        puts.Merge(results[i].put);
        deletes.Merge(results[i].erase);
        cycles.Merge(results[i].cycle);
        reads.Merge(results[i].read);
        completed += results[i].completed.load();
    }
    Emit({{"event", "phase"}, {"phase", name}, {"completed", completed},
          {"seconds", seconds}, {"logical_ops_s", completed / seconds},
          {"api_calls_s", (puts.count + deletes.count + reads.count) / seconds},
          {"put", puts.Report()}, {"delete", deletes.Report()},
          {"cycle", cycles.Report()}, {"validation_get", reads.Report()}});
}

enum class Contents { kQueue, kEmpty, kReuse };
void Resources(axiom::Database& db, const std::string& phase) {
    const auto memory = db.GetTRLMap()->GetMemoryBreakdown();
    const auto fences = db.GetFenceMemory();
    const auto reads = db.GetReadStats();
    const auto scans = db.GetScanStats();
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
        {"scan_runs_consulted", scans.runs_consulted}};
    // Keep migration walk uncertainty explicit rather than reporting an
    // inflated sample as an exact steady routing-memory result.
    if (entries != 0 && memory.mig_flips_walk == 0) {
        report["routing_bpe_without_fences"] = 8.0 * bytes / entries;
        report["routing_bpe_with_fences"] = 8.0 * (bytes + fences.total) / entries;
    }
    Emit(std::move(report));
}
void DiskFootprint(const std::string& path, const std::string& phase) {
    uint64_t files = 0, apparent = 0, allocated = 0, sst_bytes = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
        if (!entry.is_regular_file()) continue;
        struct stat status{};
        Require(::stat(entry.path().c_str(), &status) == 0, "stat failed while measuring closed database");
        ++files;
        apparent += status.st_size;
        allocated += static_cast<uint64_t>(status.st_blocks) * 512u;
        if (entry.path().extension() == ".sst") sst_bytes += status.st_size;
    }
    Emit({{"event", "disk_footprint"}, {"phase", phase}, {"files", files},
          {"apparent_bytes", apparent}, {"allocated_bytes", allocated}, {"sst_bytes", sst_bytes}});
}
void Validate(axiom::Database& db, const Options& options, Contents contents) {
    const auto interval = [&](size_t worker) {
        const uint64_t cycles = Share(options.cycles, worker, options.threads);
        const uint64_t records = Share(options.records, worker, options.threads);
        if (contents == Contents::kEmpty) return std::pair<uint64_t, uint64_t>{0, 0};
        if (contents == Contents::kReuse) return std::pair<uint64_t, uint64_t>{cycles + records, cycles + records + 1};
        return std::pair<uint64_t, uint64_t>{cycles, cycles + records};
    };
    Phase("validate-points", options.threads, [&](size_t worker, Worker& result, const auto& cancel) {
        std::vector<uint8_t> actual, expected(contents == Contents::kReuse ? 0 : options.value_bytes);
        const auto live = interval(worker);
        // Partition each count separately, as the measured writers do.
        const uint64_t written = Share(options.records, worker, options.threads) +
            Share(options.cycles, worker, options.threads) + (contents == Contents::kReuse ? 1 : 0);
        for (uint64_t ordinal = 0; ordinal < written && !cancel.load(std::memory_order_relaxed); ++ordinal) {
            const Key key = EncodeKey(worker, ordinal);
            std::error_code error;
            const auto begin = Clock::now();
            const bool found = db.Get(key.data(), key.size(), actual, error);
            result.read.Add(Nanos(Clock::now() - begin));
            Check(error);
            const bool wanted = ordinal >= live.first && ordinal < live.second;
            Require(found == wanted, "Get presence mismatch at worker=" + std::to_string(worker) +
                    " ordinal=" + std::to_string(ordinal));
            if (wanted) {
                MakeValue(key, expected);
                Require(actual == expected, "Get value mismatch");
            }
            if ((ordinal + 1) % 256 == 0 || ordinal + 1 == written)
                result.completed.store(ordinal + 1, std::memory_order_relaxed);
        }
    });
    std::vector<uint8_t> expected(contents == Contents::kReuse ? 0 : options.value_bytes);
    size_t worker = 0;
    uint64_t ordinal = interval(0).first, scanned = 0;
    Key start{};
    axiom::Database::ScanBuffer scan;
    for (;;) {
        std::error_code error;
        Require(db.Scan(start.data(), start.size(), 64, scan, error), "Scan failed");
        Check(error);
        for (size_t i = 0; i < scan.entries.size(); ++i) {
            while (worker < options.threads && ordinal == interval(worker).second) {
                ++worker;
                if (worker < options.threads) ordinal = interval(worker).first;
            }
            Require(worker < options.threads, "Scan returned an unexpected extra key");
            const Key key = EncodeKey(worker, ordinal++);
            MakeValue(key, expected);
            Require(scan.entries[i].key_len == key.size() &&
                    std::memcmp(scan.Key(i), key.data(), key.size()) == 0,
                    "Scan key/order mismatch");
            Require(scan.entries[i].value_len == expected.size() &&
                    (expected.empty() || std::memcmp(scan.Value(i), expected.data(), expected.size()) == 0),
                    "Scan value mismatch");
            start = key;
            ++scanned;
        }
        if (scan.entries.empty()) break;
        // Strict lexicographic successor, so unexpected keys in deleted gaps
        // cannot be skipped by jumping directly to the next expected key.
        for (size_t i = start.size(); i != 0; --i) if (++start[i - 1] != 0) break;
    }
    const uint64_t wanted = contents == Contents::kEmpty ? 0 :
        contents == Contents::kReuse ? options.threads : options.records;
    Require(scanned == wanted, "Scan omitted live keys");
    Emit({{"event", "validation"}, {"point_checks", options.records + options.cycles +
            (contents == Contents::kReuse ? options.threads : 0)},
          {"live_scan_keys", scanned}, {"status", "PASS"}});
}
template<class Function>
void Timed(const std::string& name, Function function) {
    const auto begin = Clock::now();
    function();
    Emit({{"event", "maintenance"}, {"phase", name},
          {"seconds", Nanos(Clock::now() - begin) / 1e9}});
}
}  // namespace

int main(int argc, char** argv) {
    struct EngineLogRedirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~EngineLogRedirect() { std::cout.rdbuf(original); }
    } engine_logs;
    try {
        const Options options = Parse(argc, argv);
        Require(!std::filesystem::exists(options.path), "database directory already exists");
        Require(std::filesystem::create_directory(options.path), "could not create fresh database directory");
        axiom::DatabaseConfig config;
        config.data_directory = options.path;
        config.disable_wal = !options.wal;
        config.size_tiered = true;
        config.rolling_bottom = true;
        config.num_memtables = std::min<size_t>(options.threads, 16);
        config.max_memtable_size = options.memtable_bytes / config.num_memtables / 2;
        config.memtable_pipeline_budget_bytes = options.memtable_bytes;
        config.memtable_expected_entry_bytes = 16 + options.value_bytes + 8;
        config.page_cache_bytes = options.cache_bytes;
        config.num_flush_threads = 2;
        config.num_flush_sort_threads = 2;
        config.num_compaction_threads = 2;
        config.merge_partitions = 4;
        config.trlmap_bit_space_power = 16;
        config.trlmap_governor_fpr = 0.01;
        Emit({{"event", "config"}, {"driver", "queue-delete-v1"}, {"db", options.path},
              {"records", options.records}, {"queue_cycles", options.cycles},
              {"threads", options.threads}, {"key_bytes", 16}, {"value_bytes", options.value_bytes},
              {"wal", options.wal ? "async" : "off"}, {"record_format", config.record_format_version},
              {"rolling_bottom", config.rolling_bottom},
              {"memtable_bytes", options.memtable_bytes}, {"cache_bytes", options.cache_bytes},
              {"initial_shards", config.num_memtables}, {"flush_threads", config.num_flush_threads},
              {"compaction_threads", config.num_compaction_threads}, {"merge_partitions", config.merge_partitions},
              {"trlmap_initial_bit_space_power", config.trlmap_bit_space_power},
              {"trlmap_governor_fpr", config.trlmap_governor_fpr},
              {"worker_workspace_bytes", options.threads * (sizeof(Worker) + options.value_bytes + 32)},
              {"validation_scan_limit", 64}, {"crash_durability_tested", false}});
        std::unique_ptr<axiom::Database> db;
        Timed("open", [&] { db = std::make_unique<axiom::Database>(config); });
        const auto publish_count = [](Worker& worker, uint64_t completed, uint64_t total) {
            if (completed % 256 == 0 || completed == total)
                worker.completed.store(completed, std::memory_order_relaxed);
        };
        Phase("fill", options.threads, [&](size_t worker, Worker& result, const auto& cancel) {
            const uint64_t count = Share(options.records, worker, options.threads);
            std::vector<uint8_t> value(options.value_bytes);
            for (uint64_t i = 0; i < count && !cancel.load(std::memory_order_relaxed); ++i) {
                const Key key = EncodeKey(worker, i);
                MakeValue(key, value);
                const auto begin = Clock::now();
                Check(db->Put(key.data(), key.size(), value.data(), value.size()));
                result.put.Add(Nanos(Clock::now() - begin));
                publish_count(result, i + 1, count);
            }
        });
        Timed("fill-flush", [&] { db->ForceFlush(); });
        Phase("queue", options.threads, [&](size_t worker, Worker& result, const auto& cancel) {
            const uint64_t count = Share(options.cycles, worker, options.threads);
            const uint64_t initial = Share(options.records, worker, options.threads);
            std::vector<uint8_t> value(options.value_bytes);
            for (uint64_t i = 0; i < count && !cancel.load(std::memory_order_relaxed); ++i) {
                const auto cycle_begin = Clock::now();
                const Key incoming = EncodeKey(worker, initial + i), outgoing = EncodeKey(worker, i);
                MakeValue(incoming, value);
                const auto put_begin = Clock::now();
                Check(db->Put(incoming.data(), incoming.size(), value.data(), value.size()));
                const auto put_end = Clock::now();
                const auto delete_begin = Clock::now();
                Check(db->Delete(outgoing.data(), outgoing.size()));
                const auto end = Clock::now();
                result.put.Add(Nanos(put_end - put_begin));
                result.erase.Add(Nanos(end - delete_begin));
                result.cycle.Add(Nanos(end - cycle_begin));
                publish_count(result, i + 1, count);
            }
        });
        Timed("queue-flush", [&] { db->ForceFlush(); });
        Timed("queue-validate", [&] { Validate(*db, options, Contents::kQueue); });
        Resources(*db, "queue-before-close");
        Timed("queue-close", [&] { db.reset(); });
        DiskFootprint(options.path, "queue-closed");
        Timed("queue-reopen", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("queue-reopen-validate", [&] { Validate(*db, options, Contents::kQueue); });
        Phase("delete-all", options.threads, [&](size_t worker, Worker& result, const auto& cancel) {
            const uint64_t count = Share(options.records, worker, options.threads);
            const uint64_t first = Share(options.cycles, worker, options.threads);
            for (uint64_t i = 0; i < count && !cancel.load(std::memory_order_relaxed); ++i) {
                const Key key = EncodeKey(worker, first + i);
                const auto begin = Clock::now();
                Check(db->Delete(key.data(), key.size()));
                result.erase.Add(Nanos(Clock::now() - begin));
                publish_count(result, i + 1, count);
            }
        });
        Timed("empty-flush", [&] { db->ForceFlush(); });
        Timed("empty-validate", [&] { Validate(*db, options, Contents::kEmpty); });
        Resources(*db, "empty-before-close");
        Timed("empty-close", [&] { db.reset(); });
        DiskFootprint(options.path, "empty-closed");
        Timed("empty-reopen", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("empty-reopen-validate", [&] { Validate(*db, options, Contents::kEmpty); });
        for (size_t worker = 0; worker < options.threads; ++worker) {
            const Key key = EncodeKey(worker, Share(options.records, worker, options.threads) +
                Share(options.cycles, worker, options.threads));
            Check(db->Put(key.data(), key.size(), nullptr, 0));
        }
        Timed("reuse-close", [&] { db.reset(); });
        Timed("reuse-reopen", [&] { db = std::make_unique<axiom::Database>(config); });
        Timed("reuse-validate", [&] { Validate(*db, options, Contents::kReuse); });
        Resources(*db, "reuse-before-close");
        Timed("final-close", [&] { db.reset(); });
        DiskFootprint(options.path, "final-closed");
        rusage usage{};
        Require(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage failed");
        Emit({{"event", "complete"}, {"status", "PASS"}, {"max_rss_kib", usage.ru_maxrss},
              {"user_cpu_seconds", usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6},
              {"system_cpu_seconds", usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6},
              {"process_fs_input_blocks", usage.ru_inblock}, {"process_fs_output_blocks", usage.ru_oublock},
              {"retained_database", options.path}});
        return 0;
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}});
        return 1;
    }
}
