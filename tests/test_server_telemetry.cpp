#include "telemetry.h"

#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace axiom::server;
void Require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void Contains(const std::string& text, const std::string& line) {
    Require(text.find(line + '\n') != std::string::npos, "incorrect server telemetry sample");
}
int main() {
    try {
        OperationMetrics metrics;
        metrics.Record(Command::Get, 1000000, false, false);
        metrics.Record(Command::Get, 1000001, true, false);
        metrics.Record(Command::Get, 11000000000, false, true);
        std::string text; metrics.AppendPrometheus(&text);
        Contains(text, "axiom_server_operation_duration_seconds_bucket{command=\"Get\",le=\"0.001\"} 1");
        Contains(text, "axiom_server_operation_duration_seconds_bucket{command=\"Get\",le=\"0.005\"} 2");
        Contains(text, "axiom_server_operation_duration_seconds_bucket{command=\"Get\",le=\"+Inf\"} 3");
        Contains(text, "axiom_server_operation_duration_seconds_count{command=\"Get\"} 3");
        Contains(text, "axiom_server_operation_duration_seconds_sum{command=\"Get\"} 11.002000001");
        Contains(text, "axiom_server_transport_failures_total{command=\"Get\"} 1");
        Contains(text, "axiom_server_engine_failures_total{command=\"Get\"} 1");
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < 4; ++i) threads.emplace_back([&] {
            for (unsigned j = 0; j < 1000; ++j) metrics.Record(Command::Put, 10, false, false);
        });
        for (auto& thread : threads) thread.join();
        text.clear(); metrics.AppendPrometheus(&text);
        Contains(text, "axiom_server_operation_duration_seconds_count{command=\"Put\"} 4000");
        Contains(text, "axiom_server_operation_duration_seconds_sum{command=\"Put\"} 0.000040000");
        try { OperationTimer timer(metrics, Command::Write); throw 1; } catch (...) {}
        { OperationTimer timer(metrics, Command::Write); timer.Finish(true, true); }
        text.clear(); metrics.AppendPrometheus(&text);
        Contains(text, "axiom_server_operation_duration_seconds_count{command=\"Write\"} 2");
        Contains(text, "axiom_server_transport_failures_total{command=\"Write\"} 1");
        Contains(text, "axiom_server_engine_failures_total{command=\"Write\"} 1");
        std::cout << "PASS fixed command latency histograms, exact units, concurrent counts and exception accounting\n";
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
