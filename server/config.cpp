#include "config.h"

#include <grpcpp/security/auth_context.h>
#include <nlohmann/json.hpp>
#include <arpa/inet.h>
#include <climits>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>

namespace axiom::server {
namespace {
using Json = nlohmann::json;
void Fields(const Json& object, std::initializer_list<const char*> names) {
    if (!object.is_object()) throw std::invalid_argument("configuration section must be an object");
    std::set<std::string> expected(names.begin(), names.end());
    for (auto it = object.begin(); it != object.end(); ++it)
        if (!expected.count(it.key())) throw std::invalid_argument("unknown configuration field: " + it.key());
    for (const auto& name : expected)
        if (!object.contains(name)) throw std::invalid_argument("missing configuration field: " + name);
}
std::string Text(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_string()) throw std::invalid_argument(std::string(key) + " must be a string");
    auto text = value.get<std::string>();
    if (text.empty() || text.find('\0') != std::string::npos)
        throw std::invalid_argument(std::string(key) + " must be nonempty and contain no NUL");
    return text;
}
std::string Path(const Json& object, const char* key) {
    auto path = Text(object, key);
    if (!std::filesystem::path(path).is_absolute())
        throw std::invalid_argument(std::string(key) + " must be an absolute path");
    return path;
}
uint64_t Number(const Json& object, const char* key, uint64_t maximum, bool allow_zero = false) {
    const auto& value = object.at(key);
    if (!value.is_number_unsigned()) throw std::invalid_argument(std::string(key) + " must be an unsigned integer");
    const auto n = value.get<uint64_t>();
    if ((!allow_zero && n == 0) || n > maximum)
        throw std::invalid_argument(std::string(key) + " is out of range");
    return n;
}
std::string Read(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read file: " + path);
    std::string contents{std::istreambuf_iterator<char>(input), {}};
    if (input.bad() || contents.empty()) throw std::runtime_error("empty or unreadable file: " + path);
    return contents;
}
} // namespace

DaemonConfig LoadConfig(const std::string& path) {
    // Reject duplicate keys as well as unknown/missing fields: a typo cannot
    // silently replace an authorization grant or a resource limit.
    std::vector<std::set<std::string>> keys;
    auto callback = [&keys](int, Json::parse_event_t event, Json& parsed) {
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get<std::string>()).second)
            throw std::invalid_argument("duplicate configuration key");
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        return true;
    };
    const auto json = Json::parse(Read(path), callback);
    auto required = json;
    if (required.is_object()) { required.erase("metrics_http"); required.erase("logging"); }
    Fields(required, {"version", "database", "listen", "tls", "principals", "limits", "sessions", "transactions"});
    if (Number(json, "version", 2) != 2) throw std::invalid_argument("unsupported configuration version");
    DaemonConfig config;
    config.database = Path(json, "database");
    config.listen = Text(json, "listen");
    // A single TCP listener. No resolver URIs, Unix sockets or implicit host.
    for (unsigned char byte : config.listen)
        if (byte <= 0x20 || byte == 0x7f)
            throw std::invalid_argument("listen cannot contain whitespace or control characters");
    const auto colon = config.listen.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == config.listen.size() ||
        config.listen.find_first_of("/ \t\r\n") != std::string::npos)
        throw std::invalid_argument("listen must be host:port or [IPv6]:port");
    const auto host = config.listen.substr(0, colon);
    if (host.front() == '[') {
        if (host.size() < 3 || host.back() != ']')
            throw std::invalid_argument("IPv6 listen address must be bracketed");
        auto address = host.substr(1, host.size() - 2);
        const auto scope = address.find('%');
        if (scope != std::string::npos) {
            const auto zone = address.substr(scope + 1);
            if (zone.empty() || zone.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::string::npos)
                throw std::invalid_argument("invalid IPv6 listen interface scope");
            address.resize(scope);
        }
        in6_addr parsed{};
        if (inet_pton(AF_INET6, address.c_str(), &parsed) != 1)
            throw std::invalid_argument("invalid IPv6 listen address");
    } else if (host.find_first_of(":[]") != std::string::npos) {
        throw std::invalid_argument("IPv6 listen address must be bracketed");
    }
    unsigned port = 0;
    for (size_t i = colon + 1; i < config.listen.size(); ++i) {
        const char c = config.listen[i];
        if (c < '0' || c > '9') throw std::invalid_argument("listen port must be numeric");
        port = port * 10 + static_cast<unsigned>(c - '0');
        if (port > 65535) throw std::invalid_argument("listen port is out of range");
    }
    if (!port) throw std::invalid_argument("listen port must be nonzero");
    const auto& tls = json.at("tls");
    Fields(tls, {"certificate", "private_key", "client_ca"});
    config.certificate = Path(tls, "certificate");
    config.private_key = Path(tls, "private_key");
    config.client_ca = Path(tls, "client_ca");
    const auto& principals = json.at("principals");
    if (!principals.is_array() || principals.empty()) throw std::invalid_argument("principals must be a nonempty array");
    for (const auto& entry : principals) {
        auto required_principal = entry;
        if (required_principal.is_object()) required_principal.erase("namespace_admin");
        Fields(required_principal, {"identity", "admin", "namespaces"});
        const auto identity = Text(entry, "identity");
        if (!entry.at("admin").is_boolean() || !entry.at("namespaces").is_object())
            throw std::invalid_argument("invalid principal admin/namespaces");
        Principal principal;
        principal.admin = entry.at("admin").get<bool>();
        if (entry.contains("namespace_admin")) {
            if (!entry.at("namespace_admin").is_boolean())
                throw std::invalid_argument("namespace_admin must be boolean");
            principal.namespace_admin = entry.at("namespace_admin").get<bool>();
        }
        for (auto it = entry.at("namespaces").begin(); it != entry.at("namespaces").end(); ++it) {
            if (it.key().empty() || it.key().find('\0') != std::string::npos || !it.value().is_string())
                throw std::invalid_argument("invalid namespace grant");
            const auto role = it.value().get<std::string>();
            if (role != "read" && role != "read_write") throw std::invalid_argument("invalid namespace role");
            principal.namespaces.emplace(it.key(), role == "read" ? Access::Read : Access::Write);
        }
        if (!config.principals.emplace(identity, std::move(principal)).second)
            throw std::invalid_argument("duplicate certificate principal");
    }
    const auto& limits = json.at("limits");
    Fields(limits, {"max_active_calls", "max_request_bytes", "max_response_bytes", "max_batch_operations",
                    "max_scan_rows", "max_rpc_duration_ms", "max_lock_wait_ms", "grpc_threads", "grpc_memory_bytes", "shutdown_grace_ms"});
    config.service.max_active_calls = Number(limits, "max_active_calls", INT_MAX);
    config.service.max_request_bytes = Number(limits, "max_request_bytes", INT_MAX);
    config.service.max_response_bytes = Number(limits, "max_response_bytes", INT_MAX);
    config.service.max_batch_operations = Number(limits, "max_batch_operations", INT_MAX);
    config.service.max_scan_rows = Number(limits, "max_scan_rows", UINT64_MAX);
    config.service.max_rpc_duration_ms = Number(limits, "max_rpc_duration_ms", INT_MAX);
    config.service.max_lock_wait_ms = Number(limits, "max_lock_wait_ms", INT_MAX, true);
    config.grpc_threads = static_cast<int>(Number(limits, "grpc_threads", INT_MAX));
    config.grpc_memory_bytes = Number(limits, "grpc_memory_bytes", SIZE_MAX);
    config.shutdown_grace_ms = static_cast<int>(Number(limits, "shutdown_grace_ms", INT_MAX));
    if (config.service.max_lock_wait_ms > config.service.max_rpc_duration_ms)
        throw std::invalid_argument("lock wait cannot exceed RPC duration");
    const auto& sessions = json.at("sessions");
    Fields(sessions, {"max_sessions", "max_sessions_per_principal", "max_lifetime_ms", "max_request_bytes"});
    config.sessions.max_sessions = Number(sessions, "max_sessions", SIZE_MAX);
    config.sessions.max_sessions_per_principal = Number(sessions, "max_sessions_per_principal", SIZE_MAX);
    config.sessions.max_lifetime_ms = Number(sessions, "max_lifetime_ms", INT64_MAX);
    config.sessions.max_request_bytes = Number(sessions, "max_request_bytes", INT_MAX);
    if (config.sessions.max_sessions_per_principal > config.sessions.max_sessions)
        throw std::invalid_argument("per-principal session limit exceeds global limit");
    const auto& transactions = json.at("transactions");
    Fields(transactions, {"max_transactions", "max_transactions_per_principal", "max_transactions_per_session",
                          "max_bytes", "max_operations", "max_idle_ms", "max_lifetime_ms", "max_lock_wait_ms"});
    config.transactions.max_transactions = Number(transactions, "max_transactions", SIZE_MAX);
    config.transactions.max_transactions_per_principal = Number(transactions, "max_transactions_per_principal", SIZE_MAX);
    config.transactions.max_transactions_per_session = Number(transactions, "max_transactions_per_session", SIZE_MAX);
    config.transactions.max_bytes = Number(transactions, "max_bytes", SIZE_MAX);
    config.transactions.max_operations = Number(transactions, "max_operations", UINT64_MAX);
    config.transactions.max_idle_ms = Number(transactions, "max_idle_ms", INT_MAX);
    config.transactions.max_lifetime_ms = Number(transactions, "max_lifetime_ms", INT_MAX);
    config.transactions.max_lock_wait_ms = Number(transactions, "max_lock_wait_ms", INT_MAX, true);
    if (config.transactions.max_transactions_per_principal > config.transactions.max_transactions ||
        config.transactions.max_transactions_per_session > config.transactions.max_transactions_per_principal ||
        config.transactions.max_idle_ms > config.transactions.max_lifetime_ms ||
        config.transactions.max_lock_wait_ms > config.service.max_lock_wait_ms)
        throw std::invalid_argument("transaction limits exceed enclosing resource or lifetime limits");
    for (const auto& entry : config.principals) {
        if (entry.first.size() > config.sessions.max_request_bytes)
            throw std::invalid_argument("certificate principal exceeds session metadata limit");
        for (const auto& grant : entry.second.namespaces)
            if (SessionStore::IsInternalNamespace(grant.first))
                throw std::invalid_argument("server metadata namespace cannot be granted to a client");
    }
    if (json.contains("metrics_http")) {
        const auto& endpoint = json.at("metrics_http");
        Fields(endpoint, {"listen", "worker_threads", "max_connections", "max_header_bytes", "max_response_bytes", "request_duration_ms"});
        HttpMetricsConfig metrics;
        metrics.listen = Text(endpoint, "listen");
        metrics.worker_threads = Number(endpoint, "worker_threads", INT_MAX);
        metrics.max_connections = Number(endpoint, "max_connections", INT_MAX);
        metrics.max_header_bytes = Number(endpoint, "max_header_bytes", INT_MAX);
        metrics.max_response_bytes = Number(endpoint, "max_response_bytes", SIZE_MAX);
        metrics.request_duration_ms = Number(endpoint, "request_duration_ms", INT_MAX);
        metrics.certificate = config.certificate; metrics.private_key = config.private_key; metrics.client_ca = config.client_ca;
        for (const auto& entry : config.principals) if (entry.second.admin) metrics.admin_identities.push_back(entry.first);
        const auto status = HttpMetrics::ValidateConfig(metrics);
        if (!status.ok()) throw std::invalid_argument(status.ToString());
        config.metrics_http = std::move(metrics);
    }
    if (json.contains("logging")) {
        const auto& logging = json.at("logging");
        const auto sink = Text(logging, "sink");
        if (sink == "stderr") Fields(logging, {"sink", "level", "slow_operation_ms"});
        else if (sink == "file") Fields(logging, {"sink", "level", "slow_operation_ms", "path", "max_file_bytes", "max_files"});
        else throw std::invalid_argument("logging sink must be stderr or file");
        const auto level = Text(logging, "level");
        if (level == "ERROR") config.logging.level = LogLevel::Error;
        else if (level == "WARN") config.logging.level = LogLevel::Warn;
        else if (level == "INFO") config.logging.level = LogLevel::Info;
        else if (level == "DEBUG") config.logging.level = LogLevel::Debug;
        else if (level == "TRACE") config.logging.level = LogLevel::Trace;
        else throw std::invalid_argument("unknown logging level");
        if (!logging.at("slow_operation_ms").is_null())
            config.logging.slow_operation_ms = Number(logging, "slow_operation_ms", UINT64_MAX / 1000000, true);
        if (sink == "file") {
            FileLoggerOptions file;
            file.path = Path(logging, "path");
            file.max_file_bytes = Number(logging, "max_file_bytes", UINT64_MAX);
            file.max_files = Number(logging, "max_files", UINT32_MAX);
            file.maximum_level = config.logging.level;
            // Resolve existing parent symlinks as well as lexical '..'. Logs
            // are ordinary OS files and must stay outside database storage.
            const auto database = std::filesystem::weakly_canonical(config.database);
            const auto destination = std::filesystem::weakly_canonical(file.path);
            const auto relative = destination.lexically_relative(database);
            if (relative.empty() || relative == "." || (!relative.empty() && *relative.begin() != ".."))
                throw std::invalid_argument("log destination must be outside the database directory");
            config.logging.file = std::move(file);
        }
    }
    auto restart_settings = json;
    restart_settings.erase("logging");
    config.restart_settings = restart_settings.dump();
    return config;
}

LoggingConfig LoadLoggingUpdate(const std::string& path, const DaemonConfig& initial) {
    auto candidate = LoadConfig(path);
    if (initial.restart_settings.empty() || candidate.restart_settings != initial.restart_settings)
        throw std::invalid_argument("non-logging configuration change requires restart");
    return std::move(candidate.logging);
}

std::shared_ptr<grpc::ServerCredentials> Credentials(const DaemonConfig& config) {
    grpc::SslServerCredentialsOptions options(GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY);
    options.pem_root_certs = Read(config.client_ca);
    options.pem_key_cert_pairs.push_back({Read(config.private_key), Read(config.certificate)});
    auto result = grpc::SslServerCredentials(options);
    if (!result) throw std::runtime_error("cannot create mutual TLS credentials");
    return result;
}

IdentityResolver CertificateIdentity(const DaemonConfig& config) {
    return [principals = config.principals](const grpc::ServerContext& context, std::string* output) {
        if (!output) return grpc::Status(grpc::StatusCode::INTERNAL, "missing identity output");
        const auto auth = context.auth_context();
        if (!auth || !auth->IsPeerAuthenticated())
            return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "client certificate required");
        const auto identities = auth->FindPropertyValues("x509_subject_alternative_name");
        if (identities.size() != 1)
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "exactly one certificate SAN identity required");
        std::string identity(identities.front().data(), identities.front().size());
        if (!principals.count(identity))
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "unknown certificate identity");
        *output = std::move(identity);
        return grpc::Status::OK;
    };
}

Authorizer CertificateAuthorizer(const DaemonConfig& config) {
    return [principals = config.principals, identify = CertificateIdentity(config)]
           (const grpc::ServerContext& context, std::string_view name, Access access) {
        std::string identity;
        auto status = identify(context, &identity);
        if (!status.ok()) return status;
        const auto& principal = principals.at(identity);
        if (access == Access::Session) return grpc::Status::OK;
        if (access == Access::Admin)
            return principal.admin ? grpc::Status::OK : grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "admin permission required");
        if (access == Access::NamespaceAdmin)
            return principal.namespace_admin ? grpc::Status::OK : grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "namespace administration permission required");
        if (SessionStore::IsInternalNamespace(name))
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "server metadata namespace is reserved");
        const auto grant = principal.namespaces.find(name.empty() ? "default" : std::string(name));
        if (grant == principal.namespaces.end() || (access == Access::Write && grant->second != Access::Write))
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "namespace permission denied");
        return grpc::Status::OK;
    };
}
} // namespace axiom::server
