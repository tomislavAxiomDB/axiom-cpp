#include "config.h"
#include <nlohmann/json.hpp>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unistd.h>

namespace {
using Json = nlohmann::json;
void Require(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error(why);
}

Json Fixture() {
    // Parser-only fixture: these paths are never opened as databases or keys.
    return {
        {"version", 2}, {"database", "/fixture/database"}, {"listen", "127.0.0.1:1443"},
        {"tls", {{"certificate", "/fixture/server.pem"}, {"private_key", "/fixture/server.key"},
                 {"client_ca", "/fixture/client-ca.pem"}}},
        {"principals", Json::array({
            {{"identity", "reader.example"}, {"admin", false}, {"namespaces", {{"default", "read"}}}},
            {{"identity", "operator.example"}, {"admin", true}, {"namespaces", {{"app", "read_write"}}}}
        })},
        {"sessions", {{"max_sessions", 64}, {"max_sessions_per_principal", 16},
                      {"max_lifetime_ms", 60000}, {"max_request_bytes", 131072}}},
        {"transactions", {{"max_transactions", 32}, {"max_transactions_per_principal", 16},
                          {"max_transactions_per_session", 4}, {"max_bytes", 262144},
                          {"max_operations", 128}, {"max_idle_ms", 10000},
                          {"max_lifetime_ms", 30000}, {"max_lock_wait_ms", 200}}},
        {"limits", {{"max_active_calls", 8}, {"max_request_bytes", 65536}, {"max_response_bytes", 131072},
                    {"max_batch_operations", 32}, {"max_scan_rows", 128}, {"max_rpc_duration_ms", 3000},
                    {"max_lock_wait_ms", 200}, {"grpc_threads", 4}, {"grpc_memory_bytes", 1048576},
                    {"shutdown_grace_ms", 4000}}}
    };
}

void Store(const std::string& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
    Require(bool(file), "cannot write configuration fixture");
}

axiom::server::DaemonConfig Parse(const std::string& path, const Json& input) {
    Store(path, input.dump());
    return axiom::server::LoadConfig(path);
}

void RejectText(const std::string& path, const std::string& text, const std::string& reason) {
    Store(path, text);
    bool rejected = false;
    try { (void)axiom::server::LoadConfig(path); }
    catch (const std::exception&) { rejected = true; }
    Require(rejected, "accepted invalid configuration: " + reason);
}

void Reject(const std::string& path, const std::function<void(Json&)>& change, const std::string& reason) {
    auto input = Fixture();
    change(input);
    RejectText(path, input.dump(), reason);
}

void Valid(const std::string& path) {
    const auto config = Parse(path, Fixture());
    Require(config.database == "/fixture/database" && config.listen == "127.0.0.1:1443" &&
            config.certificate == "/fixture/server.pem" && config.private_key == "/fixture/server.key" &&
            config.client_ca == "/fixture/client-ca.pem", "parser changed explicit paths or listener");
    Require(config.service.max_active_calls == 8 && config.service.max_request_bytes == 65536 &&
            config.service.max_response_bytes == 131072 && config.service.max_batch_operations == 32 &&
            config.service.max_scan_rows == 128 && config.service.max_rpc_duration_ms == 3000 &&
            config.service.max_lock_wait_ms == 200 && config.grpc_threads == 4 &&
            config.grpc_memory_bytes == 1048576 && config.shutdown_grace_ms == 4000,
            "parser changed explicit admission capacities");
    Require(config.sessions.max_sessions == 64 && config.sessions.max_sessions_per_principal == 16 &&
            config.sessions.max_lifetime_ms == 60000 && config.sessions.max_request_bytes == 131072,
            "parser changed explicit session limits");
    Require(config.transactions.max_transactions == 32 && config.transactions.max_transactions_per_principal == 16 &&
            config.transactions.max_transactions_per_session == 4 && config.transactions.max_bytes == 262144 &&
            config.transactions.max_operations == 128 && config.transactions.max_idle_ms == 10000 &&
            config.transactions.max_lifetime_ms == 30000 && config.transactions.max_lock_wait_ms == 200,
            "parser changed explicit transaction limits");
    const auto& reader = config.principals.at("reader.example");
    const auto& writer = config.principals.at("operator.example");
    Require(!reader.namespace_admin && !writer.namespace_admin, "existing principal gained namespace administration implicitly");
    Require(!reader.admin && reader.namespaces.at("default") == axiom::server::Access::Read &&
            writer.admin && writer.namespaces.at("app") == axiom::server::Access::Write,
            "parser changed certificate grants");
    for (const auto* listen : {"localhost:65535", "[::1]:1443", "[::]:1443", "[fe80::1%eth0]:1443"}) {
        auto input = Fixture(); input["listen"] = listen;
        Require(Parse(path, input).listen == listen, "valid explicit TCP listener rejected");
    }
    auto input = Fixture();
    input["principals"][0]["namespace_admin"] = true;
    const auto catalog = Parse(path, input).principals.at("reader.example");
    Require(catalog.namespace_admin && !catalog.admin && catalog.namespaces.at("default") == axiom::server::Access::Read,
            "explicit namespace administration changed other grants");
    input = Fixture();
    input["limits"]["max_lock_wait_ms"] = 0;
    input["transactions"]["max_lock_wait_ms"] = 0;
    Require(Parse(path, input).service.max_lock_wait_ms == 0, "zero nonblocking lock wait rejected");
    input["limits"]["max_scan_rows"] = std::numeric_limits<uint64_t>::max();
    input["limits"]["grpc_memory_bytes"] = std::numeric_limits<size_t>::max();
    Require(Parse(path, input).service.max_scan_rows == std::numeric_limits<uint64_t>::max(),
            "64-bit scan row limit was truncated");
    input = Fixture();
    input["metrics_http"] = {{"listen", "[::1]:9443"}, {"worker_threads", 2}, {"max_connections", 4},
                             {"max_header_bytes", 4096}, {"max_response_bytes", 65536}, {"request_duration_ms", 1000}};
    const auto metrics = Parse(path, input).metrics_http;
    Require(metrics && metrics->listen == "[::1]:9443" && metrics->worker_threads == 2 && metrics->max_connections == 4 &&
            metrics->max_header_bytes == 4096 && metrics->max_response_bytes == 65536 && metrics->request_duration_ms == 1000 &&
            metrics->admin_identities == std::vector<std::string>{"operator.example"}, "metrics limits or admin grants changed");
    for (const auto* field : {"worker_threads", "max_connections", "max_header_bytes", "max_response_bytes", "request_duration_ms"}) {
        auto invalid = input; invalid["metrics_http"][field] = 0;
        RejectText(path, invalid.dump(), "zero metrics capacity");
        invalid = input; invalid["metrics_http"].erase(field);
        RejectText(path, invalid.dump(), "missing metrics capacity");
    }
    auto invalid = input; invalid["metrics_http"]["listen"] = "localhost:9443";
    RejectText(path, invalid.dump(), "nonnumeric HTTPS listen address");
    invalid = input; invalid["metrics_http"]["worker_threads"] = 5;
    RejectText(path, invalid.dump(), "metrics workers exceed connections");
    invalid = input; invalid["metrics_http"]["verify_clients"] = false;
    RejectText(path, invalid.dump(), "metrics cannot disable mutual TLS");
}

void SchemaAndGrants(const std::string& path) {
    for (const auto* field : {"version", "database", "listen", "tls", "principals", "limits", "sessions", "transactions"})
        Reject(path, [field](Json& j) { j.erase(field); }, std::string("missing ") + field);
    Reject(path, [](Json& j) { j["engine"] = {{"routing_bits", 1}}; }, "engine settings in server config");
    Reject(path, [](Json& j) { j["tls"]["verify_client"] = false; }, "unknown TLS option");
    Reject(path, [](Json& j) { j["limits"]["max_requests"] = 1; }, "unknown capacity option");
    Reject(path, [](Json& j) { j["principals"][0]["role"] = "admin"; }, "unknown principal option");
    Reject(path, [](Json& j) { j["version"] = 3; }, "unsupported version");
    Reject(path, [](Json& j) { j["version"] = 1.0; }, "noninteger version");
    Reject(path, [](Json& j) { j["tls"] = Json::array(); }, "nonobject TLS section");
    Reject(path, [](Json& j) { j["principals"] = Json::array(); }, "no principals");
    Reject(path, [](Json& j) { j["principals"] = Json::object(); }, "nonarray principals");
    Reject(path, [](Json& j) { j["principals"].push_back(j["principals"][0]); }, "duplicate certificate identity");
    Reject(path, [](Json& j) { j["principals"][0]["identity"] = ""; }, "empty certificate identity");
    Reject(path, [](Json& j) { j["principals"][0]["identity"] = std::string("client\0admin", 12); }, "NUL certificate identity");
    Reject(path, [](Json& j) { j["principals"][0]["admin"] = "true"; }, "nonboolean admin grant");
    Reject(path, [](Json& j) { j["principals"][0]["namespace_admin"] = "true"; }, "nonboolean namespace administration grant");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"] = Json::array(); }, "nonobject namespace grants");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"]["default"] = "admin"; }, "unknown namespace role");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"]["default"] = true; }, "nonstring namespace role");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"][""] = "read"; }, "empty namespace grant");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"][std::string("a\0b", 3)] = "read"; }, "NUL namespace grant");
    Reject(path, [](Json& j) { j["database"] = "relative/db"; }, "relative database path");
    Reject(path, [](Json& j) { j["database"] = std::string("/db\0escape", 10); }, "NUL database path");
    for (const auto* field : {"certificate", "private_key", "client_ca"}) {
        Reject(path, [field](Json& j) { j["tls"][field] = "relative.pem"; }, std::string("relative ") + field);
        Reject(path, [field](Json& j) { j["tls"].erase(field); }, std::string("missing ") + field);
    }
    RejectText(path, "", "empty file");
    RejectText(path, "{", "truncated JSON");
    RejectText(path, Fixture().dump() + "garbage", "trailing garbage");
    RejectText(path, "[]", "nonobject top level");
    // Escaped spellings of the same key must be treated as duplicates too.
    auto duplicate = Fixture().dump();
    duplicate.insert(1, "\"vers\\u0069on\":1,");
    RejectText(path, duplicate, "duplicate escaped top-level key");
    duplicate = Fixture().dump();
    const auto grant = duplicate.find("\"default\":\"read\"");
    Require(grant != std::string::npos, "fixture lacks default grant");
    duplicate.insert(grant, "\"default\":\"read_write\",");
    RejectText(path, duplicate, "duplicate nested authorization grant");
}

void Logging(const std::string& path) {
    auto input = Fixture();
    auto config = Parse(path, input);
    Require(!config.logging.file && !config.logging.slow_operation_ms && config.logging.level == axiom::LogLevel::Info,
            "default logger settings changed");
    input["logging"] = {{"sink", "stderr"}, {"level", "WARN"}, {"slow_operation_ms", 0}};
    config = Parse(path, input);
    Require(!config.logging.file && config.logging.level == axiom::LogLevel::Warn && config.logging.slow_operation_ms == 0,
            "explicit stderr or zero threshold changed");
    input["logging"]["slow_operation_ms"] = nullptr;
    Require(!Parse(path, input).logging.slow_operation_ms, "null threshold did not disable slow log");
    input["logging"] = {{"sink", "file"}, {"level", "INFO"}, {"slow_operation_ms", 5},
                        {"path", "/fixture/logs/server.jsonl"}, {"max_file_bytes", 4096}, {"max_files", 3}};
    config = Parse(path, input);
    Require(config.logging.file && config.logging.file->path == "/fixture/logs/server.jsonl" &&
            config.logging.file->max_file_bytes == 4096 && config.logging.file->max_files == 3 &&
            config.logging.slow_operation_ms == 5, "explicit log destination or retention changed");
    for (const auto* field : {"sink", "level", "slow_operation_ms", "path", "max_file_bytes", "max_files"}) {
        auto invalid = input; invalid["logging"].erase(field);
        RejectText(path, invalid.dump(), "incomplete logging section");
    }
    for (const auto* field : {"max_file_bytes", "max_files"}) {
        auto invalid = input; invalid["logging"][field] = 0;
        RejectText(path, invalid.dump(), "zero log capacity");
    }
    for (const auto* destination : {"relative.jsonl", "/fixture/database", "/fixture/database/LOG", "/fixture/logs/../database/LOG"}) {
        auto invalid = input; invalid["logging"]["path"] = destination;
        RejectText(path, invalid.dump(), "log destination inside database or relative");
    }
    auto invalid = input; invalid["logging"]["sink"] = "stdout";
    RejectText(path, invalid.dump(), "unknown logging sink");
    invalid = input; invalid["logging"]["sink"] = "stderr";
    RejectText(path, invalid.dump(), "file fields for stderr sink");
    invalid = input; invalid["logging"]["level"] = "NOTICE";
    RejectText(path, invalid.dump(), "unknown log level");
    invalid = input; invalid["logging"]["slow_operation_ms"] = UINT64_MAX;
    RejectText(path, invalid.dump(), "threshold overflows nanoseconds");
    invalid = input; invalid["logging"]["max_files"] = uint64_t(UINT32_MAX) + 1;
    RejectText(path, invalid.dump(), "retention count overflow");
    // Existing symlinks cannot redirect an ostensibly external path into DB.
    const auto base = std::filesystem::path(path).parent_path();
    std::filesystem::create_directory(base / "database");
    std::filesystem::create_directory_symlink(base / "database", base / "logs-alias");
    invalid = input; invalid["database"] = (base / "database").string();
    invalid["logging"]["path"] = (base / "logs-alias" / "server.jsonl").string();
    RejectText(path, invalid.dump(), "symlink log destination inside database");
}

void LoggingReload(const std::string& path) {
    const auto initial = Parse(path, Fixture());
    auto candidate = Fixture();
    candidate["logging"] = {{"sink", "stderr"}, {"level", "DEBUG"}, {"slow_operation_ms", 0}};
    Store(path, candidate.dump());
    const auto update = axiom::server::LoadLoggingUpdate(path, initial);
    Require(update.level == axiom::LogLevel::Debug && update.slow_operation_ms == 0 && !update.file,
            "logging-only reload did not preserve explicit settings");
    auto reject = [&](const std::string& text) {
        Store(path, text);
        bool rejected = false;
        try { (void)axiom::server::LoadLoggingUpdate(path, initial); }
        catch (const std::exception&) { rejected = true; }
        Require(rejected, "reload accepted malformed or non-logging configuration change");
    };
    auto invalid = candidate; invalid["limits"]["grpc_threads"] = 8; reject(invalid.dump());
    invalid = candidate; invalid["listen"] = "127.0.0.1:2443"; reject(invalid.dump());
    invalid = candidate; invalid["principals"][0]["admin"] = true; reject(invalid.dump());
    reject("{");
    auto duplicate = candidate.dump(); duplicate.insert(1, "\"version\":2,"); reject(duplicate);
    Store(path, Fixture().dump());
    const auto defaults = axiom::server::LoadLoggingUpdate(path, initial);
    Require(defaults.level == axiom::LogLevel::Info && !defaults.slow_operation_ms,
            "reload of omitted logging did not restore defaults");
}

void LimitsAndListeners(const std::string& path) {
    for (const auto* field : {"max_transactions", "max_transactions_per_principal", "max_transactions_per_session",
                            "max_bytes", "max_operations", "max_idle_ms", "max_lifetime_ms"}) {
        Reject(path, [field](Json& j) { j["transactions"][field] = 0; }, "zero transaction limit");
        Reject(path, [field](Json& j) { j["transactions"][field] = -1; }, "negative transaction limit");
        Reject(path, [field](Json& j) { j["transactions"].erase(field); }, "missing transaction limit");
    }
    Reject(path, [](Json& j) { j["transactions"]["max_transactions_per_principal"] = 33; }, "principal transaction cap");
    Reject(path, [](Json& j) { j["transactions"]["max_transactions_per_session"] = 17; }, "session transaction cap");
    Reject(path, [](Json& j) { j["transactions"]["max_idle_ms"] = 30001; }, "idle exceeds lifetime");
    Reject(path, [](Json& j) { j["transactions"]["max_lock_wait_ms"] = 201; }, "transaction lock wait exceeds RPC limit");
    for (const auto* field : {"max_sessions", "max_sessions_per_principal", "max_lifetime_ms", "max_request_bytes"}) {
        Reject(path, [field](Json& j) { j["sessions"][field] = 0; }, "zero session limit");
        Reject(path, [field](Json& j) { j["sessions"][field] = -1; }, "negative session limit");
        Reject(path, [field](Json& j) { j["sessions"].erase(field); }, "missing session limit");
    }
    Reject(path, [](Json& j) { j["sessions"]["max_sessions_per_principal"] = 65; }, "per-principal limit above global");
    Reject(path, [](Json& j) { j["principals"][0]["namespaces"]["__axiom_server_sessions_v1"] = "read_write"; }, "private namespace grant");
    for (const auto* field : {"max_active_calls", "max_request_bytes", "max_response_bytes", "max_batch_operations",
                             "max_scan_rows", "max_rpc_duration_ms", "grpc_threads", "grpc_memory_bytes", "shutdown_grace_ms"}) {
        Reject(path, [field](Json& j) { j["limits"][field] = 0; }, std::string("zero ") + field);
        Reject(path, [field](Json& j) { j["limits"][field] = -1; }, std::string("negative ") + field);
        Reject(path, [field](Json& j) { j["limits"][field] = 1.5; }, std::string("fractional ") + field);
        Reject(path, [field](Json& j) { j["limits"][field] = true; }, std::string("boolean ") + field);
        Reject(path, [field](Json& j) { j["limits"].erase(field); }, std::string("missing ") + field);
    }
    for (const auto* field : {"max_active_calls", "max_request_bytes", "max_response_bytes", "max_batch_operations",
                             "max_rpc_duration_ms", "max_lock_wait_ms", "grpc_threads", "shutdown_grace_ms"})
        Reject(path, [field](Json& j) { j["limits"][field] = uint64_t(INT_MAX) + 1; }, std::string("overflow ") + field);
    Reject(path, [](Json& j) { j["limits"]["max_lock_wait_ms"] = -1; }, "negative lock wait");
    Reject(path, [](Json& j) { j["limits"]["max_lock_wait_ms"] = 3001; }, "lock wait exceeds RPC duration");
    for (const auto* listen : {":1234", "localhost", "localhost:", "localhost:0", "localhost:65536",
                              "localhost:999999999999999999999999", "localhost:12junk", "localhost:-1",
                              "localhost:1 2", "unix:/tmp/socket", "dns:///localhost:1234", "::1:1234",
                              "[]:1234", "[::1:1234", "::1]:1234", "[not-an-ip]:1234", "[[::1]]:1234",
                              "[::1%]:1234", "[::1%eth0%other]:1234", "bad\vhost:1234"})
        Reject(path, [listen](Json& j) { j["listen"] = listen; }, std::string("listener ") + listen);
}
} // namespace

int main() {
    char pattern[] = "/tmp/axiom-server-config-XXXXXX";
    const char* directory = mkdtemp(pattern);
    if (!directory) return 1;
    const std::string root(directory), path = root + "/server.json";
    try {
        Valid(path);
        SchemaAndGrants(path);
        Logging(path);
        LoggingReload(path);
        LimitsAndListeners(path);
        std::filesystem::remove_all(root);
        std::cout << "PASS strict server configuration and certificate grant parsing\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " (fixture " << root << ")\n";
        return 1;
    }
}
