#pragma once

#include "service.h"
#include "http_metrics.h"
#include "logging.h"
#include <grpcpp/security/server_credentials.h>
#include <map>
#include <optional>
#include <string>

namespace axiom::server {

struct Principal {
    bool admin = false;
    std::map<std::string, Access> namespaces;
    bool namespace_admin = false;
};
struct DaemonConfig {
    std::string database;
    std::string listen;
    std::string certificate;
    std::string private_key;
    std::string client_ca;
    std::map<std::string, Principal> principals;
    ServiceConfig service;
    SessionConfig sessions;
    TransactionConfig transactions;
    std::optional<HttpMetricsConfig> metrics_http;
    LoggingConfig logging;
    int grpc_threads = 0;
    size_t grpc_memory_bytes = 0;
    int shutdown_grace_ms = 0;
    // Canonical validated fields that require restart; never emitted to logs.
    std::string restart_settings;
};

// Strict versioned configuration; no engine settings or implicit capacities.
DaemonConfig LoadConfig(const std::string& path);
LoggingConfig LoadLoggingUpdate(const std::string& path, const DaemonConfig& initial);
std::shared_ptr<grpc::ServerCredentials> Credentials(const DaemonConfig& config);
Authorizer CertificateAuthorizer(const DaemonConfig& config);
IdentityResolver CertificateIdentity(const DaemonConfig& config);

} // namespace axiom::server
