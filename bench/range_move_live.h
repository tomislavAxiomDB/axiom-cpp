#pragma once

// Opt-in representative live-destination workload. The historical serial
// range_move_bench path does not call this code or change its Options.
#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "parallel_model_verify.h"
#include "storage_io.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace range_move_live {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
inline uint64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
inline void Check(bool good, const std::string& reason) { if (!good) throw std::runtime_error(reason); }
inline void Ok(const axiom::Status& status) { Check(status.ok(), status.ToString()); }
inline void DrainCompactions(axiom::DB& db) {
    // Called only after writers have joined and Flush has completed. Observe
    // scheduled work without forcing different compaction geometry. The outer
    // controller enforces the whole-lifecycle deadline.
    for (;;) {
        uint64_t failed = 0, quiescent = 0;
        Check(db.GetIntProperty("axiom.read-only-error", &failed), "missing error property");
        Check(!failed, "background maintenance failed");
        Check(db.GetIntProperty("axiom.compaction-quiescent", &quiescent), "missing compaction property");
        if (quiescent) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
inline std::string Quote(const std::string& text) {
    std::string result = "\"";
    for (unsigned char byte : text) {
        if (byte == '"' || byte == '\\') { result += '\\'; result += char(byte); }
        else if (byte < 32) { char hex[7]; std::snprintf(hex, sizeof(hex), "\\u%04x", byte); result += hex; }
        else result += char(byte);
    }
    return result + '"';
}
inline std::string Key(char prefix, uint64_t number) {
    char text[24]; std::snprintf(text, sizeof(text), "%c%015llu", prefix, (unsigned long long)number);
    return text;
}
inline std::string Value(uint64_t operation, size_t bytes) {
    std::string value(bytes, 'w'); char number[21];
    std::snprintf(number, sizeof(number), "%020llu", (unsigned long long)operation);
    value.replace(0, 20, number); return value;
}
inline void Phase(const char* name, uint64_t start, uint64_t count = 0, uint64_t end = 0) {
    if (!end) end = Now();
    std::cout << "{\"type\":\"phase\",\"step\":" << Quote(name)
              << ",\"start_mono_ns\":" << start << ",\"end_mono_ns\":" << end
              << ",\"seconds\":" << double(end - start) / 1e9 << ",\"keys\":" << count << "}\n" << std::flush;
}
struct Arguments {
    fs::path db_root, report_root;
    std::string raw_device;
    uint64_t keys = 0, writer_window = 0, batch = 0, writers = 0, value_bytes = 0, warmup_seconds = 0;
    uint64_t writer_operations = 0;
    uint64_t verification_workers = 0;
    bool finish_maintenance = false;
};
inline uint64_t Number(const char* value) {
    Check(value && *value, "missing numeric argument"); uint64_t result = 0;
    for (const char* p = value; *p; ++p) {
        Check(*p >= '0' && *p <= '9' && result <= (UINT64_MAX - uint64_t(*p - '0')) / 10,
              "invalid numeric argument"); result = result * 10 + uint64_t(*p - '0');
    }
    return result;
}
inline Arguments Parse(int argc, char** argv) {
    Arguments args; std::map<std::string, bool> seen;
    for (int i = 2; i < argc; i += 2) {
        Check(i + 1 < argc, "live workload arguments require values");
        const std::string name(argv[i]); Check(!seen[name], "duplicate live workload argument"); seen[name] = true;
        if (name == "--db-root") args.db_root = argv[i + 1];
        else if (name == "--raw-device") args.raw_device = argv[i + 1];
        else if (name == "--report-root") args.report_root = argv[i + 1];
        else if (name == "--keys") args.keys = Number(argv[i + 1]);
        else if (name == "--writer-key-window") args.writer_window = Number(argv[i + 1]);
        else if (name == "--writer-operations") args.writer_operations = Number(argv[i + 1]);
        else if (name == "--verification-workers") args.verification_workers = Number(argv[i + 1]);
        else if (name == "--finish-maintenance") {
            const auto value = Number(argv[i + 1]);
            Check(value <= 1, "finish-maintenance must be 0 or 1");
            args.finish_maintenance = value != 0;
        }
        else if (name == "--batch-size") args.batch = Number(argv[i + 1]);
        else if (name == "--writers") args.writers = Number(argv[i + 1]);
        else if (name == "--value-bytes") args.value_bytes = Number(argv[i + 1]);
        else if (name == "--warmup-timeout-seconds") args.warmup_seconds = Number(argv[i + 1]);
        else throw std::runtime_error("unknown live workload argument: " + name);
    }
    Check(!args.db_root.empty() && !args.report_root.empty(), "explicit DB and report roots required");
    Check(args.keys > 0 && args.keys < 1000000000000000ULL && args.writer_window == args.keys,
          "writer window must equal the explicit positive source key count and fit 15 digits");
    Check(args.value_bytes == 100 && args.batch == 1000 && args.writers == 1,
          "live profile requires 100-byte values, batch size 1000 and exactly one writer");
    Check(args.writer_operations % args.batch == 0,
          "fixed writer work must contain complete batches");
    Check(args.verification_workers > 0 && args.verification_workers <= axiom::Options{}.flush_threads,
          "explicit verification workers must fit the established worker bound");
    Check(args.warmup_seconds > 0 && args.warmup_seconds <= 3600, "invalid warmup deadline");
    args.db_root = fs::weakly_canonical(fs::absolute(args.db_root));
    args.report_root = fs::weakly_canonical(fs::absolute(args.report_root));
    const auto contains = [](const fs::path& a, const fs::path& b) {
        const auto relative = b.lexically_relative(a);
        return !relative.empty() && *relative.begin() != "..";
    };
    Check(!contains(args.db_root, args.report_root) && !contains(args.report_root, args.db_root),
          "DB and report roots must be separate directory trees");
    Check(!fs::exists(args.db_root), "live workload requires a fresh DB root");
    if (!args.raw_device.empty()) {
        Check(args.raw_device == "/dev/nvme2n1", "raw workload requires the established nvme2 device");
        struct stat device{};
        Check(::lstat(args.raw_device.c_str(), &device) == 0 && S_ISBLK(device.st_mode),
              "raw workload device must be a canonical block device");
        Check(args.db_root.parent_path() == "/axiom-range-move-raw",
              "raw workload requires an isolated logical root outside host storage");
    }
    return args;
}
struct File {
    FILE* handle = nullptr;
    explicit File(const fs::path& path) {
        handle = std::fopen(path.c_str(), "wx"); Check(handle != nullptr, "cannot create report: " + path.string());
    }
    ~File() { if (handle) std::fclose(handle); }
    void Write(const std::string& line) {
        Check(std::fwrite(line.data(), 1, line.size(), handle) == line.size() && std::fflush(handle) == 0,
              "report write failed");
    }
};
struct Histogram {
    std::array<uint64_t, 64> bins{};
    uint64_t count = 0, max_ns = 0;
    void Add(uint64_t ns) {
        size_t bin = 0; uint64_t upper = 1000;
        while (upper < ns && bin + 1 < bins.size()) {
            ++bin; upper = upper > UINT64_MAX / 2 ? UINT64_MAX : upper * 2;
        }
        ++bins[bin]; ++count; max_ns = std::max(max_ns, ns);
    }
    uint64_t Percentile(unsigned percent) const {
        if (!count) return 0;
        const uint64_t target = (count / 100) * percent + ((count % 100) * percent + 99) / 100;
        uint64_t cumulative = 0, upper = 1000;
        for (size_t i = 0; i < bins.size(); ++i) {
            cumulative += bins[i]; if (cumulative >= target) return upper;
            upper = upper > UINT64_MAX / 2 ? UINT64_MAX : upper * 2;
        }
        return UINT64_MAX;
    }
    std::string Json() const {
        std::string out = "{\"count\":" + std::to_string(count) + ",\"max_ns\":" + std::to_string(max_ns) +
            ",\"p50_upper_ns\":" + std::to_string(Percentile(50)) + ",\"p99_upper_ns\":" +
            std::to_string(Percentile(99)) + ",\"bins_start_ns\":1000,\"bins_factor\":2,\"bins\":[";
        for (size_t i = 0; i < bins.size(); ++i) out += (i ? "," : "") + std::to_string(bins[i]);
        return out + "]}";
    }
};
// The model and statistics have constant memory; no per-key/operation journal.
class Writer {
public:
    Writer(axiom::DB& db, const Arguments& args) : db_(db), args_(args), progress_(args.report_root / "writer-progress.jsonl") {
        start_ns_ = Now(); last_complete_.store(start_ns_);
        try {
            writer_ = std::thread([this] { Run(); });
            observer_ = std::thread([this] { Observe(); });
        } catch (...) { stop_.store(true); db_.BeginShutdown(); wake_.notify_all(); Join(); throw; }
    }
    ~Writer() {
        if (writer_.joinable() || observer_.joinable()) { stop_.store(true); db_.BeginShutdown(); wake_.notify_all(); Join(); }
    }
    void Warmup() {
        std::unique_lock<std::mutex> lock(mutex_);
        Check(wake_.wait_for(lock, std::chrono::seconds(args_.warmup_seconds), [&] { return ready_.load() || failed_.load(); }),
              "no naturally observed immutable owner before warmup deadline");
        if (failure_) std::rethrow_exception(failure_);
    }
    void SetPhase(unsigned phase, uint64_t at) {
        if (phase == 1) ingest_start_ns_.store(at);
        if (phase == 2) ingest_end_ns_.store(at);
        phase_.store(phase);
    }
    uint64_t Count() const { return completed_.load(); }
    void RequestStop() { stop_.store(true); wake_.notify_all(); }
    void FinishWork() {
        Check(args_.writer_operations != 0, "fixed writer work was not requested");
        if (writer_.joinable()) writer_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        if (failure_) std::rethrow_exception(failure_);
        Check(Count() == args_.writer_operations, "fixed writer work ended early");
    }
    uint64_t Stop() {
        RequestStop(); Join(); end_ns_ = Now();
        max_gap_ns_ = std::max(max_gap_ns_, end_ns_ - last_complete_.load());
        IngestGap(last_complete_.load(), end_ns_);
        if (failure_) std::rethrow_exception(failure_);
        File summary(args_.report_root / "writer-summary.json");
        summary.Write("{\"acknowledged_operations\":" + std::to_string(Count()) +
            ",\"writer_threads\":1,\"start_mono_ns\":" + std::to_string(start_ns_) +
            ",\"end_mono_ns\":" + std::to_string(end_ns_) + ",\"max_no_completion_ns\":" +
            std::to_string(max_gap_ns_) + ",\"max_no_completion_during_ingest_ns\":" + std::to_string(max_ingest_gap_ns_) +
            ",\"ingest_start_mono_ns\":" + std::to_string(ingest_start_ns_.load()) +
            ",\"ingest_end_mono_ns\":" + std::to_string(ingest_end_ns_.load()) +
            ",\"peak_immutable_sets_observed\":" + std::to_string(peak_immutable_.load()) +
            ",\"all_batch_latency\":" + all_.Json() + ",\"batch_latency_overlapping_ingest\":" +
            ingest_.Json() + "}\n");
        return Count();
    }
private:
    void IngestGap(uint64_t begin, uint64_t end) {
        const auto start = ingest_start_ns_.load(), finish = ingest_end_ns_.load();
        if (!start) return;
        begin = std::max(begin, start); if (finish) end = std::min(end, finish);
        if (end > begin) max_ingest_gap_ns_ = std::max(max_ingest_gap_ns_, end - begin);
    }
    void Join() { if (writer_.joinable()) writer_.join(); if (observer_.joinable()) observer_.join(); }
    void Fail() {
        { std::lock_guard<std::mutex> lock(mutex_); if (!failure_) failure_ = std::current_exception(); }
        failed_.store(true); stop_.store(true); wake_.notify_all();
    }
    void Run() {
        try {
            uint64_t completed = 0;
            while (!stop_.load() &&
                   (args_.writer_operations == 0 || completed < args_.writer_operations)) {
                Check(completed <= UINT64_MAX - args_.batch, "writer operation counter overflow");
                axiom::WriteBatch batch;
                for (uint64_t i = 0; i < args_.batch; ++i)
                    Ok(batch.Put(Key('x', (completed + i) % args_.writer_window), Value(completed + i, args_.value_bytes)));
                const uint64_t begin = Now();
                Ok(db_.Write({}, batch)); const uint64_t end = Now();
                all_.Add(end - begin);
                const auto ingest_start = ingest_start_ns_.load(), ingest_end = ingest_end_ns_.load();
                if (ingest_start && end >= ingest_start && (!ingest_end || begin <= ingest_end)) ingest_.Add(end - begin);
                const auto previous = last_complete_.exchange(end);
                max_gap_ns_ = std::max(max_gap_ns_, end - previous); IngestGap(previous, end);
                completed += args_.batch; completed_.store(completed);
                uint64_t immutable = 0; Check(db_.GetIntProperty("axiom.immutable-memtable-sets", &immutable), "missing immutable property");
                if (immutable > peak_immutable_.load()) peak_immutable_.store(immutable);
                if (immutable && !ready_.exchange(true)) { std::lock_guard<std::mutex> lock(mutex_); wake_.notify_all(); }
            }
        } catch (...) { Fail(); }
    }
    void Observe() {
        try {
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                const auto last = last_complete_.load(); const auto now = Now();
                progress_.Write("{\"mono_ns\":" + std::to_string(now) + ",\"phase\":" +
                    std::to_string(phase_.load()) + ",\"acknowledged_operations\":" + std::to_string(Count()) +
                    ",\"since_last_completion_ns\":" + std::to_string(now - last) + "}\n");
                if (stop_.load()) break;
                wake_.wait_for(lock, std::chrono::seconds(1), [&] { return stop_.load(); });
            }
        } catch (...) { Fail(); }
    }
    axiom::DB& db_; const Arguments& args_; File progress_;
    std::thread writer_, observer_; std::mutex mutex_; std::condition_variable wake_;
    std::exception_ptr failure_;
    std::atomic<bool> stop_{false}, ready_{false}, failed_{false};
    std::atomic<unsigned> phase_{0};
    std::atomic<uint64_t> completed_{0}, last_complete_{0}, peak_immutable_{0};
    std::atomic<uint64_t> ingest_start_ns_{0}, ingest_end_ns_{0};
    Histogram all_, ingest_; uint64_t start_ns_ = 0, end_ns_ = 0, max_gap_ns_ = 0, max_ingest_gap_ns_ = 0;
};
inline void Stats(axiom::DB& db, File& file, const char* step) {
    std::string value; Check(db.GetProperty("axiom.stats", &value), "missing engine stats");
    file.Write("{\"step\":" + Quote(step) + ",\"mono_ns\":" + std::to_string(Now()) + ",\"stats\":" + value + "}\n");
}
struct VerificationModel {
    const Arguments& args;
    uint64_t acknowledged;
    std::string imported;
    VerificationModel(const Arguments& a, uint64_t writes)
        : args(a), acknowledged(writes), imported(a.value_bytes, 'v') {}
    uint64_t Size() const { return args.keys + std::min(acknowledged, args.writer_window); }
    std::string KeyAt(uint64_t ordinal) const {
        return ordinal < args.keys ? Key('k', ordinal) : Key('x', ordinal - args.keys);
    }
    axiom::Slice ValueAt(uint64_t ordinal, std::string& scratch) const {
        if (ordinal < args.keys) return axiom::Slice(imported);
        const uint64_t i = ordinal - args.keys;
        const uint64_t operation = i + ((acknowledged - 1 - i) / args.writer_window) * args.writer_window;
        scratch = Value(operation, args.value_bytes);
        return axiom::Slice(scratch);
    }
};
inline void Verify(axiom::DB& db, const Arguments& args, uint64_t acknowledged) {
    const auto verified = axiom_bench::VerifyModel(db, VerificationModel(args, acknowledged), args.verification_workers);
    std::cout << "{\"type\":\"verification\",\"records\":" << verified.records
              << ",\"workers\":" << verified.workers << ",\"snapshot\":\"shared\","
              << "\"coverage\":\"complete-keyspace\"}\n" << std::flush;
}
inline void Empty(axiom::DB& db) {
    auto iterator = db.NewIterator(); Check(bool(iterator), "missing source verification iterator");
    iterator->SeekToFirst(); Check(!iterator->Valid(), "source range remains after deletion"); Ok(iterator->status());
}
inline void PoolStats(const axiom::storage::Mount& mount, const char* step) {
    const auto s = mount.stats();
    std::cout << "{\"type\":\"raw-pool\",\"step\":" << Quote(step)
              << ",\"capacity_bytes\":" << s.capacity_bytes << ",\"usable_bytes\":" << s.usable_bytes
              << ",\"allocated_bytes\":" << s.allocated_bytes << ",\"peak_allocated_bytes\":" << s.peak_allocated_bytes
              << ",\"reserved_bytes\":" << s.reserved_bytes << ",\"peak_occupied_bytes\":" << s.peak_occupied_bytes
              << ",\"logical_bytes\":" << s.logical_bytes << ",\"files\":" << s.files
              << ",\"allocator_bytes\":" << s.allocator_bytes << "}\n" << std::flush;
}
inline int Run(int argc, char** argv) {
    try {
        const auto args = Parse(argc, argv); const uint64_t lifecycle = Now();
        Check(std::getenv("MALLOC_ARENA_MAX") && std::string(std::getenv("MALLOC_ARENA_MAX")) == "16",
              "live profile requires MALLOC_ARENA_MAX=16");
        axiom::Options options; options.disable_wal = true;
        Check(options.memory_budget_bytes == 637534208 && options.memtable_shards == 32 &&
              options.adaptive_memtable_shards && options.memtable_bytes == 0 && options.flush_threads == 8 &&
              options.compaction_threads == 4 && options.merge_partitions == 2 && options.k_l0 == 8 &&
              options.k_general == 8 && options.l0_generations == 4 && options.routing_bits == 24 &&
              options.routing_lookahead_bits == 8 && options.routing_fill_target == 0 && options.align_small_records,
              "default Options drifted from the established range-move resource profile");
        // An enclosing mount is the existing native/public-API pool mechanism.
        // Its a/, b/ and bundle/ children all contain database data. Reports
        // remain host files, outside this logical root. The runner alone formats.
        std::unique_ptr<axiom::storage::Mount> pool;
        const axiom::storage::Options storage{axiom::storage::Backend::RawDevice, args.raw_device};
        if (!args.raw_device.empty()) {
            pool = std::make_unique<axiom::storage::Mount>(args.db_root.string(), storage);
            const auto s = pool->stats();
            Check(s.capacity_bytes == 2199023255552ULL && s.allocated_bytes == 0 && s.files == 0,
                  "raw workload requires an empty established 2 TiB pool");
            PoolStats(*pool, "empty-start");
        }
        fs::create_directories(args.report_root); axiom::storage::fs::create_directories(args.db_root);
        File stats(args.report_root / "engine-stats.jsonl");
        std::cout << "{\"type\":\"profile\",\"profile\":"
                  << Quote(pool ? "range-move-raw-v1" : "range-move-directory-v1")
                  << ",\"storage_backend\":" << Quote(pool ? "raw" : "directory")
                  << ",\"storage_path\":" << Quote(args.raw_device) << ",\"mode\":\"live-destination\","
                  << "\"keys\":" << args.keys << ",\"writer_key_window\":" << args.writer_window
                  << ",\"value_bytes\":100,\"key_bytes\":16,\"batch_size\":1000,\"writers\":1,\"wal\":false,"
                  << "\"writer_operations\":" << args.writer_operations
                  << ",\"verification_workers\":" << args.verification_workers
                  << ",\"finish_maintenance\":" << args.finish_maintenance << ","
                  << "\"db_root\":" << Quote(args.db_root.string()) << ",\"report_root\":" << Quote(args.report_root.string())
                  << ",\"memory_budget_bytes\":" << options.memory_budget_bytes << ",\"memtable_shards\":" << options.memtable_shards
                  << ",\"memtable_bytes\":" << options.memtable_bytes << ",\"adaptive_memtable_shards\":" << options.adaptive_memtable_shards
                  << ",\"flush_threads\":" << options.flush_threads << ",\"compaction_threads\":" << options.compaction_threads
                  << ",\"merge_partitions\":" << options.merge_partitions << ",\"k_l0\":" << options.k_l0
                  << ",\"k_general\":" << options.k_general << ",\"l0_generations\":" << options.l0_generations
                  << ",\"routing_bits\":" << options.routing_bits << ",\"routing_lookahead_bits\":" << options.routing_lookahead_bits
                  << ",\"routing_fill_target\":" << options.routing_fill_target << ",\"align_small_records\":" << options.align_small_records
                  << "}\n" << std::flush;
        std::unique_ptr<axiom::DB> a, b;
        uint64_t start = Now(); Ok(axiom::DB::Open(options, (args.db_root / "a").string(), &a)); Phase("open-source", start);
        start = Now(); const std::string value(args.value_bytes, 'v');
        for (uint64_t i = 0; i < args.keys;) {
            axiom::WriteBatch batch;
            for (const uint64_t end = std::min(args.keys, i + args.batch); i < end; ++i) Ok(batch.Put(Key('k', i), value));
            Ok(a->Write({}, batch));
        }
        Ok(a->Flush()); Phase("load", start, args.keys); Stats(*a, stats, "source-loaded");
        const auto lower = Key('k', 0), upper = Key('k', args.keys);
        axiom::ExportRangeOptions export_options; export_options.snapshot = a->GetSnapshot();
        axiom::ExternalFileInfo info; start = Now();
        Ok(a->ExportRange(a->DefaultColumnFamily(), lower, upper, (args.db_root / "bundle").string(), export_options, &info));
        Check(info.point_records == args.keys, "export count differs"); Phase("export", start, info.point_records);
        std::cout << "{\"type\":\"bundle\",\"data_bytes\":" << info.data_bytes << ",\"point_records\":"
                  << info.point_records << ",\"range_tombstones\":" << info.range_tombstones << "}\n" << std::flush;
        start = Now(); Ok(axiom::DB::Open(options, (args.db_root / "b").string(), &b)); Phase("open-destination", start);
        uint64_t acknowledged = 0;
        {
            Writer writer(*b, args); start = Now(); writer.Warmup(); Phase("writer-warmup", start, writer.Count());
            Stats(*b, stats, "before-ingest");
            const auto before = writer.Count(); const auto before_sample = Now();
            start = Now(); writer.SetPhase(1, start);
            const auto ingested = b->IngestExternalFile((args.db_root / "bundle").string());
            const auto finish = Now(); writer.SetPhase(2, finish);
            if (!args.writer_operations) writer.RequestStop();
            const auto after = writer.Count(); const auto after_sample = Now();
            const auto stop_start = Now();
            if (args.writer_operations && ingested.ok()) writer.FinishWork();
            acknowledged = writer.Stop(); const auto stop_end = Now();
            Ok(ingested); Phase("ingest", start, args.keys, finish);
            std::cout << "{\"type\":\"writer-ingest-interval\",\"before\":" << before << ",\"after\":" << after
                      << ",\"completed\":" << after - before
                      << ",\"counting\":\"boundary acknowledgment samples\",\"before_sample_mono_ns\":" << before_sample
                      << ",\"after_sample_mono_ns\":" << after_sample << "}\n" << std::flush;
            Phase(args.writer_operations ? "writer-finish" : "writer-stop", stop_start, acknowledged, stop_end);
        }
        Stats(*b, stats, "after-ingest"); start = Now(); Ok(b->Flush()); Phase("flush-destination", start);
        Stats(*b, stats, "destination-flushed");
        if (args.finish_maintenance) {
            start = Now(); DrainCompactions(*b); Phase("drain-destination", start);
            Stats(*b, stats, "destination-quiescent");
        }
        start = Now(); Verify(*b, args, acknowledged); Phase("verify-destination", start, args.keys + std::min(acknowledged, args.writer_window));
        start = Now(); Ok(a->DeleteRange({}, lower, upper)); Phase("delete-source-range", start, args.keys);
        export_options.snapshot = {}; start = Now(); Ok(a->Flush()); Empty(*a); Phase("flush-verify-source", start);
        if (args.finish_maintenance) {
            start = Now(); DrainCompactions(*a); Empty(*a); Phase("drain-verify-source", start);
            // Verification scans can make additional maintenance eligible.
            start = Now(); DrainCompactions(*b); Phase("drain-before-close-destination", start);
        }
        start = Now(); Ok(b->Close()); Phase("close-destination", start); b.reset();
        start = Now(); Ok(a->Close()); Phase("close-source", start); a.reset();
        if (pool) {
            start = Now(); pool->sync(); PoolStats(*pool, "closed-before-reopen"); pool.reset();
            Check(!fs::exists(args.db_root), "database files escaped the raw mount");
            Phase("close-raw-pool", start);
        }
        Phase("durable-lifecycle", lifecycle);
        options.create_if_missing = false;
        if (!args.raw_device.empty()) {
            start = Now(); pool = std::make_unique<axiom::storage::Mount>(args.db_root.string(), storage);
            PoolStats(*pool, "reopened-pool"); Phase("reopen-raw-pool", start);
        }
        start = Now(); Ok(axiom::DB::Open(options, (args.db_root / "b").string(), &b)); Phase("reopen-destination", start);
        start = Now(); Verify(*b, args, acknowledged); Phase("verify-reopened-destination", start);
        if (args.finish_maintenance) {
            start = Now(); DrainCompactions(*b); Phase("drain-reopened-destination", start);
        }
        Stats(*b, stats, "destination-reopened"); start = Now(); Ok(b->Close()); Phase("close-reopened-destination", start); b.reset();
        start = Now(); Ok(axiom::DB::Open(options, (args.db_root / "a").string(), &a)); Phase("reopen-source", start);
        start = Now(); Empty(*a); Phase("verify-reopened-source", start);
        if (args.finish_maintenance) {
            start = Now(); DrainCompactions(*a); Empty(*a); Phase("drain-reopened-source", start);
        }
        start = Now(); Ok(a->Close()); Phase("close-reopened-source", start); a.reset();
        if (pool) {
            start = Now(); pool->sync(); PoolStats(*pool, "closed-after-verification"); pool.reset();
            Check(!fs::exists(args.db_root), "database files escaped the raw mount");
            Phase("close-reopened-raw-pool", start);
        }
        Phase("verified-lifecycle", lifecycle);
        std::cout << "{\"type\":\"result\",\"status\":\"PASS\",\"source_keys\":" << args.keys
                  << ",\"acknowledged_operations\":" << acknowledged << "}\n" << std::flush;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "live range move failed: " << error.what() << '\n';
        std::cout << "{\"type\":\"result\",\"status\":\"FAIL\",\"reason\":" << Quote(error.what()) << "}\n" << std::flush;
        return 1;
    }
}
} // namespace range_move_live
