#include "snapshot_engine.h"
#include "concurrent_read_phase.h"
#include <cstdlib>
#include <unistd.h>

namespace {
struct Options {
    std::string path;
    std::string profile, profile_lock;
    bool check_config = false, reopen_only = false;
    uint64_t records = 1000000, queries = 10000, memtable_mib = 64;
    uint64_t churn_stride = 1, validation_keys = 0;
    size_t writers = 4, readers = 4, value_bytes = 128;
    uint64_t read_seconds = 0;
};
Options Parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; i += 2) {
        Require(i + 1 < argc, "option value missing");
        const std::string name = argv[i], value = argv[i + 1];
        if (name == "--db") { o.path = value; continue; }
        if (name == "--profile") { o.profile = value; continue; }
        if (name == "--profile-lock") { o.profile_lock = value; continue; }
        Require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos, "unsigned integer required");
        const auto number = std::stoull(value);
        if (name == "--records") o.records = number;
        else if (name == "--queries") o.queries = number;
        else if (name == "--writers") o.writers = number;
        else if (name == "--readers") o.readers = number;
        else if (name == "--read-seconds") o.read_seconds = number;
        else if (name == "--value-bytes") o.value_bytes = number;
        else if (name == "--memtable-mib") o.memtable_mib = number;
        else if (name == "--churn-stride") o.churn_stride = number;
        else if (name == "--validation-keys") o.validation_keys = number;
        else if (name == "--check-config") { Require(number <= 1, "check-config must be 0 or 1"); o.check_config = number; }
        else if (name == "--reopen-only") { Require(number <= 1, "reopen-only must be 0 or 1"); o.reopen_only = number; }
        else throw std::runtime_error("unknown option " + name);
    }
    Require(!o.path.empty() && o.records > 0 && o.records <= 1000000000 && o.queries > 0 &&
        o.queries <= 1000000 && o.writers > 0 && o.writers <= 32 && o.records >= o.writers &&
        o.memtable_mib >= o.writers * 8 && o.memtable_mib <= 65536 && o.value_bytes <= 16384 &&
        o.churn_stride > 0 && o.churn_stride <= o.records && o.validation_keys <= o.records &&
        o.readers > 0 && o.readers <= 96 && o.read_seconds <= 60,
        "invalid workload dimensions");
    Require(o.profile == "correctness-fixture" || o.profile == "validated-production-v1", "explicit configuration profile required");
    if (o.profile == "correctness-fixture")
        Require(o.records <= 100003 && o.memtable_mib <= 32, "fixture configuration cannot run a representative benchmark");
    else {
        Require(!o.profile_lock.empty(), "production requires the recorded configuration lock");
        Require(o.memtable_mib == 608, "production configuration cannot override the pipeline budget");
        Require(o.readers == 96 && o.read_seconds == 60,
                "production throughput requires 96 callers and 60-second read phases");
    }
    return o;
}
uint64_t Mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL; return x ^ (x >> 31);
}
bool RangeCovered(const Options& o, uint64_t row) {
    return row >= o.records / 3 && row < o.records / 3 + std::max(uint64_t{1}, o.records / 10);
}
void VersionValue(const Options& o, uint64_t row, unsigned version, std::vector<uint8_t>& value) {
    if (row % o.churn_stride != 0 && !(version == 3 && RangeCovered(o, row))) version = 0;
    Value(Encode(0, row), value);
    for (auto& byte : value) byte ^= static_cast<uint8_t>(version * 53);
}
bool Live(const Options& o, uint64_t row, unsigned version) {
    if (version == 0 || version == 3) return true;
    if (version == 1) return row % o.churn_stride != 0 || row % 11 != 0;
    return (row % o.churn_stride != 0 || row % 7 != 0) && !RangeCovered(o, row);
}
int64_t NextLive(const Options& o, int64_t row, unsigned version, bool reverse) {
    while (row >= 0 && static_cast<uint64_t>(row) < o.records && !Live(o, row, version)) {
        if (version == 2 && RangeCovered(o, row))
            row = reverse ? static_cast<int64_t>(o.records / 3) - 1
                          : static_cast<int64_t>(o.records / 3 + std::max(uint64_t{1}, o.records / 10));
        else row += reverse ? -1 : 1;
    }
    return row;
}
uint64_t ValidationRow(const Options& o, uint64_t i) {
    if (o.validation_keys == 0 || o.validation_keys == o.records) return i;
    const uint64_t first = o.records / 3, end = first + std::max(uint64_t{1}, o.records / 10);
    const uint64_t boundaries[] = {0, o.records - 1, first, end - 1, end, first ? first - 1 : 0};
    return i < 6 ? boundaries[i] % o.records : Mix(i + 0x12345678) % o.records;
}
void CheckValue(const Options& o, uint64_t row, unsigned version, axiom::Status status,
                const std::vector<uint8_t>& value, std::vector<uint8_t>& expected) {
    const bool live = Live(o, row, version);
    Require(status.ok() == live && (status.ok() || status.IsNotFound()), "snapshot presence mismatch");
    if (live) { VersionValue(o, row, version, expected); Require(value == expected, "snapshot bytes mismatch"); }
    else Require(value.empty(), "deleted key returned bytes");
}
void Phase(const std::string& name, uint64_t begin, const Latency& latency, uint64_t keys) {
    const double seconds = (Ns() - begin) / 1e9;
    Json row = {{"event", "phase"}, {"phase", name}, {"seconds", seconds}, {"calls", latency.count},
          {"calls_s", latency.count / seconds}, {"keys", keys}, {"keys_s", keys / seconds}, {"latency", latency.Report()}};
    row.update(ProcessIO()); Emit(row);
}
template<class Function>
void Timed(const std::string& phase, Function function) {
    const auto begin = Ns(); function();
    Json row = {{"event", "maintenance"}, {"phase", phase}, {"seconds", (Ns() - begin) / 1e9}};
    row.update(ProcessIO()); Emit(row);
}
void WriteVersion(SnapshotEngine& db, const Options& o, unsigned version) {
    std::atomic<bool> start{false}; std::atomic<size_t> ready{0}; std::atomic<uint64_t> completed{0};
    std::vector<std::future<Latency>> jobs;
    struct Release { std::atomic<bool>& flag; ~Release() { flag.store(true); } } release{start};
    for (size_t writer = 0; writer < o.writers; ++writer) {
        jobs.push_back(std::async(std::launch::async, [&, writer] {
            Latency latency; std::vector<uint8_t> value(o.value_bytes);
            ++ready; while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            const auto write = [&](uint64_t row) {
                const Key key = Encode(0, row);
                VersionValue(o, row, version, value);
                const bool deleting = version == 1 ? row % 11 == 0 : version == 2 && row % 7 == 0;
                const auto begin = Ns();
                Check(deleting ? db.Delete({}, Slice(key)) : db.Put({}, Slice(key), {value.data(), value.size()}));
                latency.Add(Ns() - begin); ++completed;
            };
            const auto stride = version == 0 ? uint64_t{1} : o.churn_stride;
            for (uint64_t row = writer * stride; row < o.records; row += o.writers * stride) write(row);
            if (version == 3 && o.churn_stride != 1) {
                const uint64_t end = o.records / 3 + std::max(uint64_t{1}, o.records / 10);
                for (uint64_t row = o.records / 3 + writer; row < end; row += o.writers)
                    if (row % o.churn_stride != 0) write(row);
            }
            return latency;
        }));
    }
    while (ready.load() != o.writers) std::this_thread::yield();
    const auto begin = Ns(); start.store(true, std::memory_order_release);
    Latency latency;
    for (auto& job : jobs) {
        while (job.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            Emit({{"event", "progress"}, {"phase", "write-v" + std::to_string(version)},
                {"completed", completed.load()}, {"seconds", (Ns() - begin) / 1e9}});
        latency.Merge(job.get());
    }
    Phase("write-v" + std::to_string(version), begin, latency, completed.load());
}
template<class Factory>
void ReadPhase(const Options& o, const std::string& phase, uint64_t minimum_calls, Factory factory) {
    const auto result = ConcurrentReadPhase(phase, o.readers, minimum_calls,
                                           o.read_seconds * 1000000000ULL, factory);
    Json row = {{"event", "phase"}, {"phase", phase}, {"seconds", result.seconds},
        {"calls", result.latency.count}, {"calls_s", result.latency.count / result.seconds},
        {"keys", result.keys}, {"keys_s", result.keys / result.seconds},
        {"latency", result.latency.Report()}, {"read_callers", o.readers},
        {"caller_calls", result.caller_calls}, {"minimum_calls", minimum_calls},
        {"minimum_seconds", o.read_seconds}, {"measurement", "aggregate-closed-loop"}};
    row.update(ProcessIO()); Emit(row);
}
void ReadQueries(SnapshotEngine& db, const Options& o, const SnapshotEngine::ReadOptions& read, unsigned version) {
    ReadPhase(o, "get-v" + std::to_string(version), o.queries, [&](size_t) {
        return [&, value = std::vector<uint8_t>(), expected = std::vector<uint8_t>(o.value_bytes)]
               (uint64_t i, Latency& latency) mutable {
            const auto row = Mix(i) % o.records; const auto key = Encode(0, row);
            const auto call = Ns(); const auto status = db.Get(read, Slice(key), &value);
            latency.Add(Ns() - call); CheckValue(o, row, version, status, value, expected);
            return uint64_t{1};
        };
    });
    ReadPhase(o, "multiget-v" + std::to_string(version), (o.queries + 63) / 64, [&](size_t) {
        return [&, expected = std::vector<uint8_t>(o.value_bytes), owned = std::array<Key, 64>{},
                keys = std::array<axiom::Slice, 64>{}, values = std::array<std::vector<uint8_t>, 64>{},
                statuses = std::array<axiom::Status, 64>{}, rows = std::array<uint64_t, 64>{}]
               (uint64_t batch, Latency& latency) mutable {
            const uint64_t i = batch * 64;
            const size_t n = i < o.queries ? std::min(uint64_t{64}, o.queries - i) : 64;
            for (size_t j = 0; j < n; ++j) {
                rows[j] = Mix(i + j) % o.records; owned[j] = Encode(0, rows[j]); keys[j] = Slice(owned[j]);
            }
            const auto call = Ns(); Check(db.MultiGet(read, keys.data(), n, values.data(), statuses.data()));
            latency.Add(Ns() - call);
            for (size_t j = 0; j < n; ++j) CheckValue(o, rows[j], version, statuses[j], values[j], expected);
            return uint64_t(n);
        };
    });
    for (bool reverse : {false, true}) {
        ReadPhase(o, std::string(reverse ? "reverse16-v" : "forward16-v") + std::to_string(version),
                  std::min(o.queries, uint64_t{1000}), [&](size_t) {
            return [&, iterator = db.NewIterator(read), expected = std::vector<uint8_t>(o.value_bytes)]
                   (uint64_t query, Latency& latency) mutable {
                int64_t row = static_cast<int64_t>(Mix(query) % o.records);
                const auto key = Encode(0, static_cast<uint64_t>(row));
                const auto call = Ns(); uint64_t returned = 0;
                if (reverse) iterator->SeekForPrev(Slice(key)); else iterator->Seek(Slice(key));
                for (unsigned item = 0; item < 16; ++item) {
                    row = NextLive(o, row, version, reverse);
                    if (row < 0 || static_cast<uint64_t>(row) >= o.records) {
                        Require(!iterator->Valid(), "iterator exceeded model"); break;
                    }
                    const auto expected_key = Encode(0, static_cast<uint64_t>(row));
                    VersionValue(o, row, version, expected);
                    Require(iterator->Valid() && iterator->key().compare(Slice(expected_key)) == 0 &&
                        iterator->value().compare({expected.data(), expected.size()}) == 0, "iterator bytes/order mismatch");
                    ++returned; row += reverse ? -1 : 1;
                    if (item != 15) { if (reverse) iterator->Prev(); else iterator->Next(); }
                }
                Check(iterator->status()); latency.Add(Ns() - call);
                return returned;
            };
        });
    }
}
void ValidateAll(SnapshotEngine& db, const Options& o, const SnapshotEngine::ReadOptions& read, unsigned version, const char* phase) {
    std::vector<uint8_t> expected(o.value_bytes);
    uint64_t live = 0, last_progress = Ns();
    const auto validation_begin = last_progress;
    const uint64_t checks = o.validation_keys ? o.validation_keys : o.records;
    for (uint64_t begin = 0; begin < checks;) {
        const size_t n = std::min(uint64_t{64}, checks - begin);
        std::array<Key, 64> owned; std::array<axiom::Slice, 64> keys;
        std::array<std::vector<uint8_t>, 64> values; std::array<axiom::Status, 64> statuses;
        for (size_t j = 0; j < n; ++j) { owned[j] = Encode(0, ValidationRow(o, begin + j)); keys[j] = Slice(owned[j]); }
        Check(db.MultiGet(read, keys.data(), n, values.data(), statuses.data()));
        for (size_t j = 0; j < n; ++j) { CheckValue(o, ValidationRow(o, begin + j), version, statuses[j], values[j], expected); live += statuses[j].ok(); }
        begin += n;
        if (Ns() - last_progress >= 5000000000ULL) {
            Emit({{"event", "progress"}, {"phase", phase}, {"part", "points"},
                {"completed", begin}, {"seconds", (Ns() - validation_begin) / 1e9}});
            last_progress = Ns();
        }
    }
    auto iterator = db.NewIterator(read); uint64_t scanned = 0;
    if (checks < o.records) {
        const uint64_t windows = std::min(checks, uint64_t{1000});
        for (uint64_t i = 0; i < windows; ++i) {
            const auto start = ValidationRow(o, i); const auto key = Encode(0, start);
            iterator->Seek(Slice(key)); int64_t row = start;
            for (unsigned item = 0; item < 16; ++item) {
                row = NextLive(o, row, version, false);
                if (static_cast<uint64_t>(row) >= o.records) {
                    Require(!iterator->Valid(), "sampled iterator exceeded model"); break;
                }
                const auto expected_key = Encode(0, row); VersionValue(o, row, version, expected);
                Require(iterator->Valid() && iterator->key().compare(Slice(expected_key)) == 0 &&
                    iterator->value().compare({expected.data(), expected.size()}) == 0, "sampled iterator model mismatch");
                ++scanned; ++row; iterator->Next();
            }
            Check(iterator->status());
        }
    } else {
    iterator->SeekToFirst();
    for (uint64_t row = 0; row < o.records; ++row) {
        if (!Live(o, row, version)) continue;
        const auto key = Encode(0, row); VersionValue(o, row, version, expected);
        Require(iterator->Valid() && iterator->key().compare(Slice(key)) == 0 &&
            iterator->value().compare({expected.data(), expected.size()}) == 0, "full iterator model mismatch");
        ++scanned; iterator->Next();
        if ((row & 4095) == 0 && Ns() - last_progress >= 5000000000ULL) {
            Emit({{"event", "progress"}, {"phase", phase}, {"part", "iterator"},
                {"completed", row + 1}, {"seconds", (Ns() - validation_begin) / 1e9}});
            last_progress = Ns();
        }
    }
    Require(!iterator->Valid() && iterator->status().ok() && scanned == live, "incomplete full iterator");
    }
    Emit({{"event", "validation"}, {"phase", phase}, {"version", version}, {"status", "PASS"},
          {"scope", checks < o.records ? "sampled" : "full"},
          {"point_checks", checks}, {"live_rows", live}, {"scan_rows", scanned}});
}

void Resources(SnapshotEngine& db, const char* phase) {
    Json result = db.Resources();
    result["event"] = "resources"; result["phase"] = phase;
    result.update(ProcessIO());
    Emit(result);
}
}

int main(int argc, char** argv) {
    struct Redirect {
        std::streambuf* original = std::cout.rdbuf(std::cerr.rdbuf());
        ~Redirect() { std::cout.rdbuf(original); }
    } redirect;
    try {
        const auto o = Parse(argc, argv);
        const bool production = o.profile == "validated-production-v1";
        auto settings = SnapshotEngine::BuildSettings(o.path, o.writers, o.memtable_mib << 20, production);
        if (o.reopen_only) SnapshotEngine::RequireExisting(settings);
        const auto engine_config = SnapshotEngine::Configuration(settings);
        if (production) {
            std::ifstream file(o.profile_lock);
            Require(bool(file), "configuration lock unavailable");
            const auto lock = Json::parse(file);
            Require(lock.at("profile") == o.profile, "configuration lock profile mismatch");
            Require(lock.at("engines").at(engine_config.at("engine").get<std::string>()) == engine_config,
                    "effective engine configuration differs from the recorded baseline");
            Json environment = Json::object();
            for (char** item = environ; *item; ++item) {
                const std::string entry = *item;
                const auto separator = entry.find('=');
                const auto name = entry.substr(0, separator);
                if (name.rfind("AXIOM_", 0) == 0 || name == "MALLOC_ARENA_MAX" ||
                    name == "LD_PRELOAD" || name == "MALLOC_CONF" || name == "LC_ALL" || name == "TZ")
                    environment[name] = entry.substr(separator + 1);
            }
            Require(environment == lock.at("environment").at(engine_config.at("engine").get<std::string>()),
                    "effective environment differs from the recorded baseline");
        }
        Json config = {{"event", "config"}, {"driver", o.reopen_only ? "snapshot-reopen-v1" : "snapshot-reads-v4"}, {"db", o.path},
            {"profile", o.profile}, {"engine_config", engine_config},
            {"records", o.records}, {"queries", o.queries}, {"writers", o.writers}, {"read_callers", o.readers}, {"read_seconds", o.read_seconds},
            {"read_measurement", "aggregate-closed-loop"}, {"read_query_partition", "caller-strided-prefix"},
            {"churn_stride", o.churn_stride}, {"validation_keys", o.validation_keys},
            {"key_bytes", 16}, {"value_bytes", o.value_bytes}, {"crash_durability_tested", false},
            {"scan_latency_includes_model_check", true}, {"harness_histogram_bytes_per_writer", sizeof(Latency)},
            {"harness_histogram_bytes_per_reader", sizeof(Latency)}};
        config.update(engine_config);
        if (o.reopen_only) {
            config["data_version"] = 3;
            config["read_measurement"] = "not-measured";
            config["validation_callers"] = 1;
        }
        Emit(config);
        if (o.check_config) return 0; // No database directory, mount or device access.
        if (o.reopen_only) {
            Require(std::filesystem::is_directory(o.path),
                    "an existing workload database directory is required");
            SnapshotEngine::CheckStorage(settings, false);
            std::unique_ptr<SnapshotEngine> db;
            Emit({{"event", "phase_start"}, {"phase", "reopen"}});
            Timed("reopen", [&] { db = std::make_unique<SnapshotEngine>(o.path, settings); });
            Timed("validate-reopened", [&] { ValidateAll(*db, o, {}, 3, "validate-reopened"); });
            Resources(*db, "reopened");
            const uint64_t disk = db->DiskBytes(), sst = db->SSTBytes();
            Timed("final-close", [&] { db.reset(); });
            rusage usage{}; Require(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage failed");
            Json complete = {{"event", "complete"}, {"status", "PASS"},
                {"max_rss_kib", usage.ru_maxrss}, {"disk_bytes", disk}, {"sst_bytes", sst},
                {"disk_measurement_phase", "before-final-close"},
                {"user_cpu_seconds", usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6},
                {"system_cpu_seconds", usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6}};
            complete.update(ProcessIO()); Emit(complete);
            return 0;
        }
        SnapshotEngine::CheckStorage(settings, true);
        Require(!std::filesystem::exists(o.path) && std::filesystem::create_directory(o.path),
                "a fresh nonexistent database directory is required");
        std::unique_ptr<SnapshotEngine> db;
        Timed("open", [&] { db = std::make_unique<SnapshotEngine>(o.path, settings); });
        WriteVersion(*db, o, 0);
        Timed("flush-v0", [&] { db->ForceFlush(); });
        std::array<SnapshotEngine::ReadOptions, 3> views;
        views[0].snapshot = db->GetSnapshot();
        auto idle = db->NewIterator(views[0]); idle->SeekToFirst();
        WriteVersion(*db, o, 1);
        Timed("flush-v1", [&] { db->ForceFlush(); });
        views[1].snapshot = db->GetSnapshot();
        WriteVersion(*db, o, 2);
        Timed("range-delete", [&] {
            const auto first = Encode(0, o.records / 3), last = Encode(0, o.records / 3 + std::max(uint64_t{1}, o.records / 10));
            Check(db->DeleteRange(Slice(first), Slice(last)));
        });
        Timed("flush-v2", [&] { db->ForceFlush(); });
        views[2].snapshot = db->GetSnapshot();
        Resources(*db, "pinned");
        for (unsigned version = 0; version < 3; ++version) {
            ReadQueries(*db, o, views[version], version);
            const std::string phase = "validate-v" + std::to_string(version);
            Timed(phase, [&] { ValidateAll(*db, o, views[version], version, phase.c_str()); });
        }
        idle->SeekToLast();
        const auto last_key = Encode(0, o.records - 1);
        Require(idle->Valid() && idle->key().compare(Slice(last_key)) == 0, "idle iterator lost its snapshot");
        idle.reset(); views = {};
        uint64_t snapshots;
        Require(db->GetIntProperty("axiom.num-snapshots", &snapshots) && snapshots == 0, "snapshot registration leaked");
        Resources(*db, "released");
        WriteVersion(*db, o, 3);
        Timed("flush-v3", [&] { db->ForceFlush(); });
        Timed("validate-v3", [&] { ValidateAll(*db, o, {}, 3, "validate-v3"); });
        Resources(*db, "reclaimed-candidate");
        Timed("close", [&] { db.reset(); });
        Timed("reopen", [&] { db = std::make_unique<SnapshotEngine>(o.path, settings); });
        Timed("validate-reopened", [&] { ValidateAll(*db, o, {}, 3, "validate-reopened"); });
        Resources(*db, "reopened");
        const uint64_t disk = db->DiskBytes(), sst = db->SSTBytes();
        Timed("final-close", [&] { db.reset(); });
        rusage usage{}; Require(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage failed");
        Json complete = {{"event", "complete"}, {"status", "PASS"}, {"max_rss_kib", usage.ru_maxrss},
            {"disk_bytes", disk}, {"sst_bytes", sst}, {"disk_measurement_phase", "before-final-close"},
            {"user_cpu_seconds", usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6},
            {"system_cpu_seconds", usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6}};
        complete.update(ProcessIO()); Emit(complete);
    } catch (const std::exception& error) {
        Emit({{"event", "failure"}, {"message", error.what()}}); return 1;
    }
}
