#include "axiom/db.h"
#include "axiom/statistics.h"
#include "storage_io.h"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace {
void Require(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }

// Existing bounded public-API correctness geometry, not a benchmark profile.
axiom::Options Fixture() {
    axiom::Options options;
    options.disable_wal = true;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10;
    options.flush_threads = 2;
    options.compaction_threads = 2;
    options.k_l0 = 2;
    options.k_general = 2;
    options.routing_bits = 12;
    return options;
}

void LiveDatabase(const std::string& root) {
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), root, &db));
    uint64_t invalid_output = 71;
    Require(!db->GetIntProperty(axiom::Slice(nullptr, 1), &invalid_output) && invalid_output == 71,
            "invalid integer-property slice was dereferenced or changed output");
    axiom::StatisticsSnapshot empty;
    Ok(axiom::CollectStatistics(*db, &empty));
    Require(!empty.wal && !empty.storage_pool, "directory/no-WAL statistics invented optional metrics");
    Require(!empty.routing_bits_per_entry_without_fences, "empty routing table reported bits per entry");
    Require(empty.transactions == 0 && empty.snapshots == 0, "new database has live readers");
    Require(axiom::CollectStatistics(*db, nullptr).IsInvalidArgument(), "null statistics output accepted");

    Ok(db->Put({}, "key", "value"));
    std::vector<uint8_t> value;
    Ok(db->Get({}, "key", &value));
    axiom::StatisticsSnapshot memory;
    Ok(axiom::CollectStatistics(*db, &memory));
    Require(memory.disk_gets == empty.disk_gets, "memtable-only Get counted as a disk lookup");

    auto held = db->GetSnapshot();
    Require(bool(held), "snapshot was not registered");
    axiom::TransactionOptions transaction_options;
    transaction_options.mode = axiom::TransactionOptions::Mode::kPessimistic;
    std::unique_ptr<axiom::Transaction> transaction;
    Ok(db->BeginTransaction({}, transaction_options, &transaction));
    Ok(transaction->TrackForUpdate(db->DefaultColumnFamily(), "key"));
    axiom::StatisticsSnapshot active;
    Ok(axiom::CollectStatistics(*db, &active));
    Require(active.transactions == 1 && active.transaction_locks == 1,
            "statistics did not expose the live transaction and held lock");
    Require(active.snapshots >= 2, "statistics lost live snapshot registrations");
    Require(active.transaction_lock_waiters == 0, "uncontended lock acquired a waiter");
    Ok(transaction->Rollback());
    transaction.reset();
    held = {};

    Ok(db->Flush());
    Ok(db->Get({}, "key", &value));
    Require(db->Get({}, "missing", &value).IsNotFound(), "missing key did not remain missing");
    {
        auto iterator = db->NewIterator();
        iterator->SeekToFirst();
        Require(iterator->Valid() && iterator->key().ToString() == "key", "scan failed in statistics fixture");
        iterator->Next();
        Ok(iterator->status());
    }
    axiom::StatisticsSnapshot loaded;
    Ok(axiom::CollectStatistics(*db, &loaded));
    Require(loaded.transactions == 0 && loaded.transaction_locks == 0 && loaded.snapshots == 0,
            "closed readers remained in statistics");
    Require(loaded.disk_gets > memory.disk_gets && loaded.probes > memory.probes,
            "disk reads were not exposed in statistics");
    Require(loaded.scan_calls > memory.scan_calls, "scan counters did not advance");
    uint64_t run_count = 0;
    for (auto count : loaded.runs_per_tier) run_count += count;
    Require(run_count > 0 && loaded.routing_bytes_without_fences > 0 && loaded.physical_route_entries > 0,
            "flushed database has no routing/run accounting");
    Require(loaded.routing_bits_per_entry_without_fences.has_value(), "stable populated routing ratio was omitted");
    std::string rendered;
    Ok(axiom::FormatPrometheus(loaded, &rendered));
    Require(rendered.find("axiom_wal_sync_") == std::string::npos &&
            rendered.find("axiom_storage_pool_") == std::string::npos,
            "exporter fabricated absent WAL/pool metrics");
    Require(loaded.wal_error == 0 && loaded.terminal_io_error == 0 && loaded.io_retrying_requests == 0 &&
            loaded.shutdown_in_progress == 0 && loaded.requires_reopen == 0 &&
            loaded.background_error == 0 && loaded.failed_background_jobs == 0 &&
            loaded.background_recovery_requires_reopen == 0 && loaded.read_only_error == 0 &&
            rendered.find("\naxiom_wal_error_errno 0\n") != std::string::npos,
            "healthy no-WAL error state changed or disappeared");

    Ok(db->Close());
    std::string before;
    Ok(axiom::FormatPrometheus(loaded, &before));
    const auto closed = axiom::CollectStatistics(*db, &loaded);
    Require(closed.code() == axiom::Status::Code::kShutdownInProgress, "closed statistics lost typed shutdown status");
    Ok(axiom::FormatPrometheus(loaded, &rendered));
    Require(rendered == before, "failed collection changed the caller's last successful sample");
}

void WalAndPool(const std::string& root) {
    {
        auto options = Fixture();
        options.disable_wal = false;
        std::unique_ptr<axiom::DB> db;
        Ok(axiom::DB::Open(options, root + "/wal", &db));
        axiom::WriteOptions writes;
        writes.sync = true;
        Ok(db->Put(writes, "durable", "value"));
        axiom::StatisticsSnapshot snapshot;
        Ok(axiom::CollectStatistics(*db, &snapshot));
        Require(snapshot.wal && snapshot.wal->sync_requests > 0 &&
                snapshot.wal->sync_completions > 0 && snapshot.wal->sync_errors == 0,
                "WAL sync counters did not describe the durable write");
        std::string text;
        Ok(axiom::FormatPrometheus(snapshot, &text));
        Require(text.find("# TYPE axiom_wal_sync_requests_total counter\n") != std::string::npos,
                "WAL counters were not exported");
        Require(text.find("submitted_blocks") == std::string::npos && text.find("pipeline") == std::string::npos,
                "process-global WAL pipeline counters were attributed to one database");
        Ok(db->Close());
    }
    {
        // Ordinary temporary-file pool only. Never use the raw benchmark device.
        axiom::storage::Options storage{axiom::storage::Backend::PrewrittenFile, root + "/pool"};
        axiom::storage::CreatePrewrittenFile(storage.path, 256ull << 20);
        axiom::storage::Mount mount(root + "/pool-db", storage);
        std::unique_ptr<axiom::DB> db;
        Ok(axiom::DB::Open(Fixture(), root + "/pool-db", &db));
        Ok(db->Put({}, "pool-key", "pool-value"));
        Ok(db->Flush());
        axiom::StatisticsSnapshot snapshot;
        Ok(axiom::CollectStatistics(*db, &snapshot));
        // The facade's Options owns a Directory mount. An enclosing pool
        // intercepts its I/O but is not exposed by the existing DB property.
        // Missing observability must stay absent, never become a zero gauge.
        Require(!snapshot.storage_pool, "facade invented counters for an externally owned pool");
        const auto pool = mount.stats();
        Require(pool.allocated_bytes > 0 && pool.peak_allocated_bytes >= pool.allocated_bytes,
                "external pool fixture has no actual allocated storage");
        snapshot.storage_pool = axiom::StatisticsSnapshot::StoragePool{
            pool.allocated_bytes, pool.peak_allocated_bytes,
            pool.peak_occupied_bytes, pool.retired_pinned_bytes};
        std::string text;
        Ok(axiom::FormatPrometheus(snapshot, &text));
        Require(text.find("# TYPE axiom_storage_pool_allocated_bytes gauge\n") != std::string::npos,
                "backing pool bytes were not exported as gauges");
        Require(text.find("axiom_storage_pool_allocated_bytes " + std::to_string(pool.allocated_bytes) + "\n") != std::string::npos,
                "formatter changed the externally supplied pool byte count");
        Ok(db->Close());
    }
}

class CommaLocale final : public std::numpunct<char> {
    char do_decimal_point() const override { return ','; }
    char do_thousands_sep() const override { return '.'; }
    std::string do_grouping() const override { return "\3"; }
};

void Formatting() {
    axiom::StatisticsSnapshot snapshot;
    snapshot.disk_gets = std::numeric_limits<uint64_t>::max();
    snapshot.get_device_ns = std::numeric_limits<uint64_t>::max();
    snapshot.scan_device_ns = 1;
    snapshot.routing_bits_per_entry_without_fences = 28.25;
    snapshot.runs_per_tier = {3, 0, 7};
    snapshot.storage_pool = axiom::StatisticsSnapshot::StoragePool{42, 70, 90, 8};
    snapshot.wal = axiom::StatisticsSnapshot::Wal{11, 10, 1, true};
    std::string output;
    const std::locale original = std::locale();
    std::locale::global(std::locale(original, new CommaLocale));
    const auto formatted = axiom::FormatPrometheus(snapshot, &output);
    std::locale::global(original);
    Ok(formatted);
    Require(output.find("axiom_disk_gets_total 18446744073709551615\n") != std::string::npos,
            "large integer counters were rounded or localized");
    Require(output.find("axiom_get_device_service_seconds_total 18446744073.709551615\n") != std::string::npos &&
            output.find("axiom_scan_device_service_seconds_total 0.000000001\n") != std::string::npos,
            "nanoseconds were rounded, localized, or exported in the wrong unit");
    Require(output.find("axiom_routing_bits_per_entry_without_fences 28.25\n") != std::string::npos,
            "routing ratio used the process locale");
    Require(output.find("axiom_runs{tier=\"1\"} 0\n") != std::string::npos,
            "empty intermediate tier disappeared from metrics");
    Require(output.back() == '\n', "exposition lacks its final newline");

    std::set<std::string> types, samples;
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind("# TYPE ", 0) == 0) {
            const auto end = line.find(' ', 7);
            Require(end != std::string::npos && types.insert(line.substr(7, end - 7)).second,
                    "duplicate or malformed metric TYPE");
        } else if (!line.empty() && line.front() != '#') {
            const auto end = line.find(' ');
            const auto sample = line.substr(0, end);
            const auto name = sample.substr(0, sample.find('{'));
            Require(types.count(name) && samples.insert(sample).second, "missing type or duplicate metric series");
        }
    }

    Ok(axiom::FormatPrometheus(snapshot, &output, "node\\path\"\n東京"));
    const std::string label = "instance=\"node\\\\path\\\"\\n東京\"";
    Require(output.find("axiom_disk_gets_total{" + label + "} 18446744073709551615\n") != std::string::npos &&
            output.find("axiom_runs{" + label + ",tier=\"2\"} 7\n") != std::string::npos,
            "instance label was not escaped without changing UTF-8 or tier labels");

    const std::string unchanged = output;
    for (const auto& invalid : {std::string("bad\0label", 9), std::string("\xc0\xaf"),
                               std::string("\xed\xa0\x80"), std::string("\xf4\x90\x80\x80"),
                               std::string("\xe2\x82"), std::string("\x80")}) {
        Require(axiom::FormatPrometheus(snapshot, &output, invalid).IsInvalidArgument() && output == unchanged,
                "invalid UTF-8/NUL label changed output or was accepted");
    }
    Require(axiom::FormatPrometheus(snapshot, nullptr).IsInvalidArgument(), "null formatter output accepted");
    for (double invalid : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(), -1.0}) {
        snapshot.routing_bits_per_entry_without_fences = invalid;
        Require(axiom::FormatPrometheus(snapshot, &output).IsInvalidArgument() && output == unchanged,
                "invalid ratio changed output or was accepted");
    }
    snapshot.routing_bits_per_entry_without_fences.reset();
    Ok(axiom::FormatPrometheus(snapshot, &output));
    Require(output.find("axiom_routing_bits_per_entry_without_fences") == std::string::npos,
            "absent unstable/empty routing ratio was fabricated as zero");
}
} // namespace

int main() {
    char pattern[] = "/tmp/axiom-statistics-XXXXXX";
    const char* path = mkdtemp(pattern);
    if (!path) return 1;
    const std::string root(path);
    try {
        Formatting();
        LiveDatabase(root + "/directory");
        WalAndPool(root);
        std::filesystem::remove_all(root);
        std::cout << "PASS cold statistics and Prometheus exposition\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " (fixture " << root << ")\n";
        return 1;
    }
}
