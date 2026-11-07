#pragma once

#include "axiom/status.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axiom::server {

// Optional HTTPS exporter. Every capacity is explicit. Connections require a
// trusted client certificate with exactly one SAN matching an administrator.
// No engine or storage configuration is changed by enabling the exporter.
struct HttpMetricsConfig {
    std::string listen, certificate, private_key, client_ca;
    std::vector<std::string> admin_identities;
    size_t worker_threads = 0, max_connections = 0;
    size_t max_header_bytes = 0, max_response_bytes = 0;
    int64_t request_duration_ms = 0;
};

class HttpMetrics {
public:
    using Producer = std::function<Status(std::string*)>;
    static Status ValidateConfig(const HttpMetricsConfig&);
    static Status Open(HttpMetricsConfig, Producer, std::unique_ptr<HttpMetrics>*);
    ~HttpMetrics();
    HttpMetrics(const HttpMetrics&) = delete;
    HttpMetrics& operator=(const HttpMetrics&) = delete;
    // Stop wakes network I/O and refuses admission. Wait joins any collection
    // already in native code; its database must remain alive until Wait ends.
    void Stop() noexcept;
    void Wait() noexcept;
private:
    struct Impl;
    explicit HttpMetrics(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

} // namespace axiom::server
