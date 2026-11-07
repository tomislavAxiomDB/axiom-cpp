#include "logging.h"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <thread>
#include <unistd.h>

namespace {
using namespace axiom;
using namespace axiom::server;
using Json = nlohmann::json;
void Require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::vector<Json> Read(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::vector<Json> records;
    for (std::string line; std::getline(input, line);) records.push_back(Json::parse(line));
    Require(!input.bad(), "cannot read logger fixture");
    for (const auto& record : records)
        Require(record.at("time_unix_ms").is_number_integer() && record.at("time_unix_ms").get<int64_t>() > 0 &&
                record.at("level").is_string() && record.at("component").is_string(), "missing structured fields");
    return records;
}
void Records(const std::filesystem::path& root) {
    LoggingConfig config;
    config.file = FileLoggerOptions{(root / "records.jsonl").string(), 8192, 2, LogLevel::Info};
    config.slow_operation_ms = 5;
    std::shared_ptr<ServerLogging> logging; Ok(ServerLogging::Open(config, &logging));
    logging->Event(LogLevel::Info, "ready", "newline\nquote\"tab\t");
    logging->Event(LogLevel::Debug, "hidden", "filtered");
    OperationMetrics metrics(&ServerLogging::Completed, logging.get());
    metrics.Record(Command::Put, 4999999, false, false);
    metrics.Record(Command::Get, 5000000, true, false);
    metrics.Record(Command::Scan, 5000001, false, true);
    const std::string message("value\0\n\xff", 8);
    auto engine = logging->engine_logger();
    Ok(engine->Log(LogLevel::Warn, "database", message));
    Ok(logging->Flush());
    const auto records = Read(config.file->path);
    Require(records.size() == 4, "level or threshold filtering changed");
    Require(records[0].at("event") == "ready" && records[0].at("detail") == "newline\nquote\"tab\t", "JSON escaping changed content");
    Require(records[1].at("event") == "slow_operation" && records[1].at("command") == "Get" &&
            records[1].at("elapsed_ns") == 5000000 && records[1].at("transport_failure") == true &&
            records[1].at("engine_failure") == false, "slow operation outcome or boundary lost");
    Require(records[2].at("command") == "Scan" && records[2].at("engine_failure") == true, "engine failure outcome lost");
    Require(records[3].at("component") == "database" && records[3].at("level") == "WARN" &&
            records[3].at("message").get<std::string>() == std::string("value\0\n", 7) + "\xef\xbf\xbd", "binary diagnostic damaged JSON framing");
    const auto bytes = std::filesystem::file_size(config.file->path);
    logging->Event(LogLevel::Info, "oversize", std::string(8192, 'x'));
    Require(logging->failure_count() == 1 && std::filesystem::file_size(config.file->path) == bytes,
            "oversize diagnostic was partly written or failure hidden");
    Require(engine->Log(LogLevel::Info, "database", std::string(8192, 'x')).IsInvalidArgument() &&
            engine->failure_count() == 1 && logging->failure_count() == 2, "engine sink error did not propagate to diagnostics");
    // The engine adapter owns the sink after its server wrapper is released.
    logging.reset();
    Ok(engine->Log(LogLevel::Info, "database", "after wrapper destruction"));
    std::shared_ptr<ServerLogging> other;
    Require(ServerLogging::Open(config, &other).IsBusy(), "live engine adapter lost sink ownership");
    engine.reset();
    Ok(ServerLogging::Open(config, &other));
}
void Rotation(const std::filesystem::path& root) {
    LoggingConfig config;
    config.file = FileLoggerOptions{(root / "rotate.jsonl").string(), 512, 3, LogLevel::Info};
    std::shared_ptr<ServerLogging> logging; Ok(ServerLogging::Open(config, &logging));
    for (unsigned i = 0; i < 40; ++i) logging->Event(LogLevel::Info, "rotation", std::to_string(i));
    // No threshold means no slow records, including a very long operation.
    logging->SlowOperation(Command::Get, UINT64_MAX, false, false);
    Ok(logging->Flush());
    Require(logging->failure_count() == 0, "rotation failed");
    for (unsigned i = 0; i < 3; ++i) {
        const auto path = config.file->path + (i ? "." + std::to_string(i) : "");
        Require(std::filesystem::file_size(path) <= 512, "rotation exceeded file budget");
        const auto records = Read(path);
        Require(!records.empty(), "empty rotation");
        for (const auto& record : records) Require(record.at("event") == "rotation", "disabled slow log emitted");
    }
    Require(!std::filesystem::exists(config.file->path + ".3"), "rotation exceeded retention");
}
void RuntimeSettings(const std::filesystem::path& root) {
    LoggingConfig config;
    config.file = FileLoggerOptions{(root / "runtime.jsonl").string(), 1u << 20, 1, LogLevel::Info};
    std::shared_ptr<ServerLogging> logging; Ok(ServerLogging::Open(config, &logging));
    auto engine = logging->engine_logger();
    config.level = LogLevel::Debug; config.slow_operation_ms = 0;
    Ok(logging->Reconfigure(config));
    Require(engine->Enabled(LogLevel::Debug), "engine verbosity did not change");
    Ok(engine->Log(LogLevel::Debug, "database", "runtime debug"));
    logging->SlowOperation(Command::Get, 0, false, false);
    auto rejected = config; rejected.level = LogLevel::Error;
    rejected.file->max_files = 2;
    Require(logging->Reconfigure(rejected).IsInvalidArgument() && engine->Enabled(LogLevel::Debug),
            "rejected retention change partially changed verbosity");
    rejected = config; rejected.slow_operation_ms = UINT64_MAX;
    Require(logging->Reconfigure(rejected).IsInvalidArgument(), "overflowing runtime threshold accepted");
    rejected = config; rejected.level = static_cast<LogLevel>(255);
    Require(logging->Reconfigure(rejected).IsInvalidArgument() &&
            engine->SetMaximumLevel(static_cast<LogLevel>(255)).IsInvalidArgument() &&
            engine->maximum_level() == LogLevel::Debug, "invalid verbosity changed live setting");
    config.level = LogLevel::Warn; config.slow_operation_ms.reset();
    Ok(logging->Reconfigure(config));
    Require(!engine->Enabled(LogLevel::Info), "verbosity reduction did not reach engine");
    logging->SlowOperation(Command::Get, UINT64_MAX, false, false);
    logging->Event(LogLevel::Info, "hidden", "filtered");
    Ok(logging->Flush());
    Require(Read(config.file->path).size() == 2, "runtime level/threshold filtering changed");
    std::atomic<bool> good{true};
    std::thread writer([&] {
        for (unsigned i = 0; i < 500; ++i) {
            if (!engine->Log(LogLevel::Debug, "database", "concurrent setting update").ok()) good = false;
            logging->SlowOperation(Command::Get, 1000000, false, false);
        }
    });
    for (unsigned i = 0; i < 500; ++i) {
        config.level = i % 2 ? LogLevel::Error : LogLevel::Debug;
        config.slow_operation_ms = i % 2 ? std::optional<uint64_t>{} : std::optional<uint64_t>{0};
        if (!logging->Reconfigure(config).ok()) good = false;
    }
    writer.join(); Require(good && logging->failure_count() == 0, "concurrent logging reload failed");
    Ok(logging->Flush());
    (void)Read(config.file->path); // Every concurrent emission remains complete JSON.
    std::shared_ptr<ServerLogging> competing;
    Require(ServerLogging::Open(config, &competing).IsBusy(), "reload released sink ownership");
}
}
int main() {
    char pattern[] = "/tmp/axiom-server-logging-XXXXXX";
    const char* name = mkdtemp(pattern); if (!name) return 1;
    const std::filesystem::path root(name);
    try {
        Records(root); Rotation(root); RuntimeSettings(root);
        std::filesystem::remove_all(root);
        std::cout << "PASS structured diagnostics, threshold boundaries, failure accounting, ownership and bounded rotation\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " (fixture " << root << ")\n"; return 1;
    }
}
