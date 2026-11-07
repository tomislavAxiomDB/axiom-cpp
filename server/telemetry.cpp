#include "telemetry.h"

namespace axiom::server {
namespace {
constexpr std::array<uint64_t, 9> kUpperNs{
    1000000, 5000000, 10000000, 50000000, 100000000, 500000000, 1000000000, 5000000000, 10000000000};
constexpr std::array<const char*, 10> kUpperSeconds{
    "0.001", "0.005", "0.01", "0.05", "0.1", "0.5", "1", "5", "10", "+Inf"};
constexpr std::array<const char*, static_cast<size_t>(Command::Count)> kNames{
    "OpenSession", "CloseSession", "BeginTransaction", "TransactionGet", "TransactionWrite", "TransactionScan",
    "CommitTransaction", "AbortTransaction", "Get", "Put", "Delete", "DeleteRange", "Write", "MultiGet", "Scan", "Health", "Metrics",
    "ListNamespaces", "CreateNamespace", "DropNamespace"};
std::string Seconds(uint64_t nanoseconds) {
    auto fraction = std::to_string(nanoseconds % 1000000000);
    return std::to_string(nanoseconds / 1000000000) + '.' + std::string(9 - fraction.size(), '0') + fraction;
}
void Sample(std::string& out, const char* name, const char* command, uint64_t value) {
    out += name; out += "{command=\""; out += command; out += "\"} "; out += std::to_string(value); out += '\n';
}
}
const char* CommandName(Command command) noexcept {
    const auto index = static_cast<size_t>(command);
    return index < kNames.size() ? kNames[index] : "Unknown";
}
void OperationMetrics::Record(Command command, uint64_t elapsed, bool transport, bool engine) noexcept {
    const auto index = static_cast<size_t>(command);
    if (index >= commands_.size()) return;
    auto& counters = commands_[index];
    size_t bucket = 0;
    while (bucket < kUpperNs.size() && elapsed > kUpperNs[bucket]) ++bucket;
    counters.buckets[bucket].fetch_add(1, std::memory_order_relaxed);
    counters.elapsed_ns.fetch_add(elapsed, std::memory_order_relaxed);
    if (transport) counters.transport_failures.fetch_add(1, std::memory_order_relaxed);
    if (engine) counters.engine_failures.fetch_add(1, std::memory_order_relaxed);
    if (completed_) completed_(owner_, command, elapsed, transport, engine);
}
void OperationMetrics::AppendPrometheus(std::string* output) const {
    if (!output) return;
    auto& out = *output;
    out += "# HELP axiom_server_operation_duration_seconds Server gRPC handling time including authentication, admission and stream backpressure.\n"
           "# TYPE axiom_server_operation_duration_seconds histogram\n";
    for (size_t command = 0; command < commands_.size(); ++command) {
        const auto& counters = commands_[command];
        uint64_t cumulative = 0;
        for (size_t bucket = 0; bucket < counters.buckets.size(); ++bucket) {
            cumulative += counters.buckets[bucket].load(std::memory_order_relaxed);
            out += "axiom_server_operation_duration_seconds_bucket{command=\""; out += kNames[command];
            out += "\",le=\""; out += kUpperSeconds[bucket]; out += "\"} "; out += std::to_string(cumulative); out += '\n';
        }
        Sample(out, "axiom_server_operation_duration_seconds_count", kNames[command], cumulative);
        out += "axiom_server_operation_duration_seconds_sum{command=\""; out += kNames[command]; out += "\"} ";
        out += Seconds(counters.elapsed_ns.load(std::memory_order_relaxed)); out += '\n';
    }
    out += "# HELP axiom_server_transport_failures_total gRPC calls returning a non-OK transport status.\n"
           "# TYPE axiom_server_transport_failures_total counter\n";
    for (size_t command = 0; command < commands_.size(); ++command)
        Sample(out, "axiom_server_transport_failures_total", kNames[command], commands_[command].transport_failures.load(std::memory_order_relaxed));
    out += "# HELP axiom_server_engine_failures_total Delivered gRPC replies with a non-OK engine outcome, including NotFound.\n"
           "# TYPE axiom_server_engine_failures_total counter\n";
    for (size_t command = 0; command < commands_.size(); ++command)
        Sample(out, "axiom_server_engine_failures_total", kNames[command], commands_[command].engine_failures.load(std::memory_order_relaxed));
}
} // namespace axiom::server
