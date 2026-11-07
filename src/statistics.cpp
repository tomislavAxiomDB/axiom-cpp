#include "axiom/statistics.h"
#include "axiom/db.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <new>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace axiom {
namespace {
enum class Kind { Gauge, Counter, Seconds };
struct Field {
    const char* property;
    uint64_t StatisticsSnapshot::*member;
    const char* metric;
    const char* help;
    Kind kind;
};

// This finite schema deliberately reuses existing counters. The source field,
// units, and metric type stay together so a scrape cannot change their meaning.
constexpr Field kJsonFields[] = {
    {"snapshots", &StatisticsSnapshot::snapshots, "axiom_snapshots", "Live database snapshots.", Kind::Gauge},
    {"routing_bytes_without_fences", &StatisticsSnapshot::routing_bytes_without_fences, "axiom_routing_bytes_without_fences", "Allocated routing capacity excluding fences; not process RSS.", Kind::Gauge},
    {"physical_route_entries", &StatisticsSnapshot::physical_route_entries, "axiom_routing_physical_entries", "Physical route entries including migration duplicates.", Kind::Gauge},
    {"duplicate_route_entries", &StatisticsSnapshot::duplicate_route_entries, "axiom_routing_duplicate_entries", "Duplicate route entries observed during the routing walk.", Kind::Gauge},
    {"migration_flips_during_walk", &StatisticsSnapshot::migration_flips_during_walk, "axiom_routing_migration_flips_during_walk", "Migration flips observed during this routing walk.", Kind::Gauge},
    {"gets", &StatisticsSnapshot::disk_gets, "axiom_disk_gets_total", "Get paths that consulted disk routing, including misses; not all API Get calls.", Kind::Counter},
    {"probes", &StatisticsSnapshot::probes, "axiom_routing_probes_total", "Routing candidate probes.", Kind::Counter},
    {"false_probes", &StatisticsSnapshot::false_probes, "axiom_routing_false_probes_total", "False routing candidate probes.", Kind::Counter},
    {"stale_probes", &StatisticsSnapshot::stale_probes, "axiom_routing_stale_probes_total", "Stale routing candidate probes.", Kind::Counter},
    {"page_reads", &StatisticsSnapshot::page_reads, "axiom_page_reads_total", "Point-read and scan pages, including cached scan prefixes; not physical device operations.", Kind::Counter},
    {"get_device_ops", &StatisticsSnapshot::get_device_ops, "axiom_get_device_operations_total", "Point-read device operations excluding cache hits.", Kind::Counter},
    {"get_device_ns", &StatisticsSnapshot::get_device_ns, "axiom_get_device_service_seconds_total", "Summed point-read device service after admission; not request latency.", Kind::Seconds},
    {"scan_device_ops", &StatisticsSnapshot::scan_device_ops, "axiom_scan_device_operations_total", "Scan device operations excluding cache hits.", Kind::Counter},
    {"scan_device_ns", &StatisticsSnapshot::scan_device_ns, "axiom_scan_device_service_seconds_total", "Summed scan device service after admission; not request latency.", Kind::Seconds},
    {"scan_calls", &StatisticsSnapshot::scan_calls, "axiom_scan_calls_total", "Engine scan calls.", Kind::Counter},
    {"scan_waves", &StatisticsSnapshot::scan_waves, "axiom_scan_waves_total", "Engine scan scheduling waves.", Kind::Counter},
    {"scan_runs_consulted", &StatisticsSnapshot::scan_runs_consulted, "axiom_scan_runs_consulted_total", "Runs consulted by scans.", Kind::Counter},
    {"scan_memtable_tail_records", &StatisticsSnapshot::scan_memtable_tail_records, "axiom_scan_memtable_tail_records_total", "Memtable tail records examined by scans.", Kind::Counter},
    {"scan_memtable_index_builds", &StatisticsSnapshot::scan_memtable_index_builds, "axiom_scan_memtable_index_builds_total", "Memtable index builds for scans.", Kind::Counter},
    {"scan_pages_read", &StatisticsSnapshot::scan_pages_read, "axiom_scan_pages_read_total", "Pages read by scans.", Kind::Counter},
    {"scan_pages_decoded", &StatisticsSnapshot::scan_pages_decoded, "axiom_scan_pages_decoded_total", "Pages decoded by scans.", Kind::Counter},
    {"obsolete_file_bytes", &StatisticsSnapshot::obsolete_file_bytes, "axiom_obsolete_file_bytes", "Bytes retained by obsolete database files.", Kind::Gauge},
    {"reclamation_errors", &StatisticsSnapshot::reclamation_errors, "axiom_reclamation_errors_total", "Database file reclamation errors.", Kind::Counter},
};

constexpr Field kIntegerFields[] = {
    {"axiom.num-transactions", &StatisticsSnapshot::transactions, "axiom_transactions", "Live database transactions.", Kind::Gauge},
    {"axiom.transaction-locks", &StatisticsSnapshot::transaction_locks, "axiom_transaction_locks", "Held transaction key and range locks.", Kind::Gauge},
    {"axiom.transaction-lock-waiters", &StatisticsSnapshot::transaction_lock_waiters, "axiom_transaction_lock_waiters", "Transaction lock waiters.", Kind::Gauge},
    {"axiom.compaction-filter-refusals", &StatisticsSnapshot::compaction_filter_refusals, "axiom_compaction_filter_refusals_total", "Compaction filter safety refusals.", Kind::Counter},
    {"axiom.write-pressure-percent", &StatisticsSnapshot::write_pressure_percent, "axiom_write_pressure_percent", "Write pressure; slowing begins at 100 and stopping at 200.", Kind::Gauge},
    {"axiom.immutable-memtable-sets", &StatisticsSnapshot::immutable_memtable_sets, "axiom_immutable_memtable_sets", "Immutable memtable sets awaiting retirement.", Kind::Gauge},
    {"axiom.retired-empty-memtable-sets", &StatisticsSnapshot::retired_empty_memtable_sets, "axiom_retired_empty_memtable_sets", "Empty retired memtable sets awaiting reclamation.", Kind::Gauge},
    {"axiom.no-slowdown-rejections", &StatisticsSnapshot::no_slowdown_rejections, "axiom_no_slowdown_rejections_total", "Writes rejected by the no-slowdown admission policy.", Kind::Counter},
    {"axiom.logger-errors", &StatisticsSnapshot::logger_errors, "axiom_logger_errors_total", "Database diagnostic failures; these do not imply mutation failure.", Kind::Counter},
    {"axiom.wal-error", &StatisticsSnapshot::wal_error, "axiom_wal_error_errno", "Sticky per-database WAL errno; zero means no recorded error.", Kind::Gauge},
    {"axiom.terminal-io-error", &StatisticsSnapshot::terminal_io_error, "axiom_terminal_io_error_errno", "Recorded terminal I/O errno; zero means no recorded error.", Kind::Gauge},
    {"axiom.io-retrying-requests", &StatisticsSnapshot::io_retrying_requests, "axiom_io_retrying_requests", "Requests currently waiting to retry environmental I/O refusals.", Kind::Gauge},
    {"axiom.shutdown-in-progress", &StatisticsSnapshot::shutdown_in_progress, "axiom_shutdown_in_progress", "Terminal shutdown intent or worker stop has been published.", Kind::Gauge},
    {"axiom.requires-reopen", &StatisticsSnapshot::requires_reopen, "axiom_requires_reopen", "Routing state requires recovery before further use.", Kind::Gauge},
    {"axiom.background-error", &StatisticsSnapshot::background_error, "axiom_background_error_errno", "Latched background I/O errno; successful retries require explicit Resume to clear it.", Kind::Gauge},
    {"axiom.failed-background-jobs", &StatisticsSnapshot::failed_background_jobs, "axiom_failed_background_jobs", "Failed background owners that have not completed successfully.", Kind::Gauge},
    {"axiom.background-recovery-requires-reopen", &StatisticsSnapshot::background_recovery_requires_reopen, "axiom_background_recovery_requires_reopen", "A failed background owner cannot establish safe recovery in this open instance.", Kind::Gauge},
    {"axiom.read-only-error", &StatisticsSnapshot::read_only_error, "axiom_read_only_error", "New mutations are stopped by recorded database errors.", Kind::Gauge},
};

uint64_t Unsigned(const nlohmann::json& value) {
    if (!value.is_number_unsigned()) throw std::invalid_argument("expected an unsigned statistics counter");
    return value.get<uint64_t>();
}

uint64_t Unsigned(const nlohmann::json& object, const char* key) {
    return Unsigned(object.at(key));
}

Status Closed() {
    // All queried properties are part of the DB facade's fixed contract. A
    // false result from these known properties means Close has taken the lock.
    return Status::ShutdownInProgress("database closed during statistics collection");
}

bool ValidLabel(std::string_view value) {
    // Exposition is UTF-8. Reject NUL and malformed/overlong encodings rather
    // than letting an arbitrary instance name corrupt the entire scrape.
    for (size_t i = 0; i < value.size();) {
        const auto first = static_cast<unsigned char>(value[i++]);
        if (first == 0) return false;
        if (first < 0x80) continue;
        unsigned remaining;
        uint32_t codepoint, minimum;
        if (first >= 0xc2 && first <= 0xdf) { remaining = 1; codepoint = first & 0x1f; minimum = 0x80; }
        else if (first >= 0xe0 && first <= 0xef) { remaining = 2; codepoint = first & 0x0f; minimum = 0x800; }
        else if (first >= 0xf0 && first <= 0xf4) { remaining = 3; codepoint = first & 0x07; minimum = 0x10000; }
        else return false;
        if (remaining > value.size() - i) return false;
        while (remaining--) {
            const auto next = static_cast<unsigned char>(value[i++]);
            if ((next & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        if (codepoint < minimum || codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
    }
    return true;
}

std::string InstanceLabel(std::string_view instance) {
    if (instance.empty()) return {};
    std::string result = "instance=\"";
    for (char byte : instance) {
        if (byte == '\\') result += "\\\\";
        else if (byte == '"') result += "\\\"";
        else if (byte == '\n') result += "\\n";
        else result += byte;
    }
    result += '"';
    return result;
}

void Metadata(std::ostream& out, const char* name, const char* help, Kind kind) {
    // Names and help are fixed ASCII literals with no escaping needed.
    out << "# HELP " << name << ' ' << help << '\n'
        << "# TYPE " << name << (kind == Kind::Gauge ? " gauge\n" : " counter\n");
}

void SamplePrefix(std::ostream& out, const char* name, const std::string& label) {
    out << name;
    if (!label.empty()) out << '{' << label << '}';
    out << ' ';
}

void Metric(std::ostream& out, const char* name, const char* help, Kind kind,
            uint64_t value, const std::string& label) {
    Metadata(out, name, help, kind);
    SamplePrefix(out, name, label);
    if (kind == Kind::Seconds) {
        // Convert without rounding a 64-bit count through double.
        out << value / 1000000000 << '.' << std::setfill('0') << std::setw(9)
            << value % 1000000000 << std::setfill(' ');
    } else {
        out << value;
    }
    out << '\n';
}
} // namespace

Status CollectStatistics(const DB& db, StatisticsSnapshot* output) {
    if (!output) return Status::InvalidArgument("null statistics output");
    try {
        StatisticsSnapshot snapshot;
        std::string encoded;
        if (!db.GetProperty("axiom.stats", &encoded)) return Closed();
        const auto stats = nlohmann::json::parse(encoded);
        for (const auto& field : kJsonFields) snapshot.*(field.member) = Unsigned(stats, field.property);
        const auto& runs = stats.at("runs_per_tier");
        if (!runs.is_array()) return Status::Corruption("statistics runs_per_tier is not an array");
        snapshot.runs_per_tier.reserve(runs.size());
        for (const auto& count : runs) snapshot.runs_per_tier.push_back(Unsigned(count));
        if (stats.contains("routing_bpe_without_fences")) {
            const double bits = stats.at("routing_bpe_without_fences").get<double>();
            if (!std::isfinite(bits) || bits < 0)
                return Status::Corruption("invalid routing bits per entry in statistics");
            snapshot.routing_bits_per_entry_without_fences = bits;
        }
        if (stats.contains("pool_allocated_bytes")) {
            snapshot.storage_pool = StatisticsSnapshot::StoragePool{
                Unsigned(stats, "pool_allocated_bytes"), Unsigned(stats, "pool_peak_allocated_bytes"),
                Unsigned(stats, "pool_peak_occupied_bytes"), Unsigned(stats, "pool_retired_pinned_bytes")};
        }
        for (const auto& field : kIntegerFields)
            if (!db.GetIntProperty(field.property, &(snapshot.*(field.member)))) return Closed();
        if (!db.GetProperty("axiom.read-service", &encoded)) return Closed();
        const auto service = nlohmann::json::parse(encoded);
        if (!service.is_object()) return Status::Corruption("read-service statistics is not an object");
        if (service.contains("wal")) {
            const auto& wal = service.at("wal");
            snapshot.wal = StatisticsSnapshot::Wal{Unsigned(wal, "requests"), Unsigned(wal, "completions"),
                Unsigned(wal, "errors"), wal.at("busy").get<bool>()};
        }
        *output = std::move(snapshot);
        return Status::OK();
    } catch (const nlohmann::json::exception& error) {
        return Status::Corruption(std::string("invalid statistics property: ") + error.what());
    } catch (const std::invalid_argument& error) {
        return Status::Corruption(error.what());
    } catch (const std::bad_alloc&) {
        return Status::IOError("statistics allocation failed");
    } catch (const std::system_error& error) {
        return Status::FromError(error.code());
    }
}

Status FormatPrometheus(const StatisticsSnapshot& snapshot, std::string* output, std::string_view instance) {
    if (!output) return Status::InvalidArgument("null Prometheus output");
    if (!ValidLabel(instance)) return Status::InvalidArgument("instance label must be UTF-8 without NUL");
    if (snapshot.routing_bits_per_entry_without_fences &&
        (!std::isfinite(*snapshot.routing_bits_per_entry_without_fences) ||
         *snapshot.routing_bits_per_entry_without_fences < 0))
        return Status::InvalidArgument("routing bits per entry must be finite and nonnegative");
    try {
        const auto label = InstanceLabel(instance);
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out.exceptions(std::ios::badbit | std::ios::failbit);
        for (const auto& field : kJsonFields)
            Metric(out, field.metric, field.help, field.kind, snapshot.*(field.member), label);
        for (const auto& field : kIntegerFields)
            Metric(out, field.metric, field.help, field.kind, snapshot.*(field.member), label);
        if (snapshot.routing_bits_per_entry_without_fences) {
            constexpr const char* name = "axiom_routing_bits_per_entry_without_fences";
            Metadata(out, name, "Routing bits per distinct entry excluding fences; omitted when the walk is unstable or empty.", Kind::Gauge);
            SamplePrefix(out, name, label);
            out << std::setprecision(std::numeric_limits<double>::max_digits10)
                << *snapshot.routing_bits_per_entry_without_fences << '\n';
        }
        constexpr const char* runs = "axiom_runs";
        Metadata(out, runs, "Database runs by tier.", Kind::Gauge);
        for (size_t tier = 0; tier < snapshot.runs_per_tier.size(); ++tier) {
            auto tier_label = label;
            if (!tier_label.empty()) tier_label += ',';
            tier_label += "tier=\"" + std::to_string(tier) + "\"";
            SamplePrefix(out, runs, tier_label);
            out << snapshot.runs_per_tier[tier] << '\n';
        }
        if (snapshot.storage_pool) {
            const auto& pool = *snapshot.storage_pool;
            Metric(out, "axiom_storage_pool_allocated_bytes", "Allocated bytes in the backing storage pool, which may be shared.", Kind::Gauge, pool.allocated_bytes, label);
            Metric(out, "axiom_storage_pool_peak_allocated_bytes", "Peak allocated bytes in the backing storage pool, which may be shared.", Kind::Gauge, pool.peak_allocated_bytes, label);
            Metric(out, "axiom_storage_pool_peak_occupied_bytes", "Peak occupied bytes in the backing storage pool, which may be shared.", Kind::Gauge, pool.peak_occupied_bytes, label);
            Metric(out, "axiom_storage_pool_retired_pinned_bytes", "Retired pinned bytes in the backing storage pool, which may be shared.", Kind::Gauge, pool.retired_pinned_bytes, label);
        }
        if (snapshot.wal) {
            const auto& wal = *snapshot.wal;
            Metric(out, "axiom_wal_sync_requests_total", "Database WAL sync requests.", Kind::Counter, wal.sync_requests, label);
            Metric(out, "axiom_wal_sync_completions_total", "Database WAL sync completions.", Kind::Counter, wal.sync_completions, label);
            Metric(out, "axiom_wal_sync_errors_total", "Database WAL sync errors.", Kind::Counter, wal.sync_errors, label);
            Metric(out, "axiom_wal_sync_busy", "Whether a database WAL sync is active.", Kind::Gauge, wal.sync_busy, label);
        }
        auto formatted = out.str();
        output->swap(formatted);
        return Status::OK();
    } catch (const std::bad_alloc&) {
        return Status::IOError("Prometheus formatting allocation failed");
    } catch (const std::system_error& error) {
        return Status::FromError(error.code());
    }
}
} // namespace axiom
