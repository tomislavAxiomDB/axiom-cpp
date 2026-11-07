#pragma once

#include "axiom/logger.h"
#include "telemetry.h"

#include <memory>
#include <optional>

namespace axiom::server {

struct LoggingConfig {
    LogLevel level = LogLevel::Info;
    // Absent means stderr. File paths and retention are always explicit.
    std::optional<FileLoggerOptions> file;
    // Absent disables the slow log; zero records every completed request.
    std::optional<uint64_t> slow_operation_ms;
};

// One process-owned sink shared by lifecycle, request and engine diagnostics.
// It emits JSON lines, never stores keys/values/authentication material from an
// RPC, and never treats a logging failure as a failed database mutation.
class ServerLogging {
public:
    static Status Open(const LoggingConfig&, std::shared_ptr<ServerLogging>*);
    std::shared_ptr<Logger> engine_logger() const noexcept { return engine_; }
    void Event(LogLevel, std::string_view event, std::string_view detail) noexcept;
    void SlowOperation(Command, uint64_t elapsed_ns, bool transport_failure, bool engine_failure) noexcept;
    static void Completed(void*, Command, uint64_t, bool, bool) noexcept;
    uint64_t failure_count() const noexcept;
    Status Flush() noexcept;
    // Change verbosity and slow-call reporting while retaining the same sink
    // and retention limits. Validate every requested setting before publishing.
    Status Reconfigure(const LoggingConfig&);
private:
    struct State;
    class EngineLogger;
    ServerLogging(std::shared_ptr<State>, std::shared_ptr<Logger>);
    std::shared_ptr<State> state_;
    std::shared_ptr<Logger> engine_;
};

} // namespace axiom::server
