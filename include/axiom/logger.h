#pragma once

#include "axiom/status.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace axiom {

enum class LogLevel : uint8_t { Error, Warn, Info, Debug, Trace };
const char* LogLevelName(LogLevel level) noexcept;

// A runtime-owned diagnostic sink. Logging failure never establishes failure
// or rollback of a database mutation. failure_count() reports failed Log/Flush
// attempts separately. Callers should check Enabled before formatting a line.
//
// Subclasses must make Write/FlushSink thread-safe, must not call back into the
// emitting database, and must not retain borrowed component/message views.
// Exceptions from a custom sink are contained and reported as IOError.
class Logger {
public:
    explicit Logger(LogLevel maximum_level);
    virtual ~Logger() = default;
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    bool Enabled(LogLevel level) const noexcept;
    Status Log(LogLevel level, std::string_view component, std::string_view message) noexcept;
    Status Flush() noexcept;
    uint64_t failure_count() const noexcept { return failures_.load(std::memory_order_relaxed); }
    LogLevel maximum_level() const noexcept { return maximum_level_.load(std::memory_order_relaxed); }
    // Concurrent emissions may finish under the preceding level. Invalid
    // levels leave the current setting unchanged; sink ownership is retained.
    Status SetMaximumLevel(LogLevel level) noexcept;
protected:
    virtual Status Write(LogLevel, std::string_view component, std::string_view message) = 0;
    virtual Status FlushSink() { return {}; }
private:
    std::atomic<LogLevel> maximum_level_;
    std::atomic<uint64_t> failures_{0};
};

// Text sinks preserve message bytes, adding a newline only when absent. They
// do not prefix a component/level, preserving existing parsed diagnostic lines.
// Custom sinks receive those fields separately and may format them differently.
// Stderr is captured by a private duplicated descriptor at construction.
Status CreateStderrLogger(LogLevel maximum_level, std::shared_ptr<Logger>* output);

struct FileLoggerOptions {
    std::string path;             // Explicit absolute OS filesystem path.
    uint64_t max_file_bytes = 0;  // Required, including the final newline.
    uint32_t max_files = 0;       // Required: active file plus retained rotations.
    LogLevel maximum_level = LogLevel::Info;
};

// Uses ordinary filesystem syscalls, never the database's raw storage shim.
// Select an off-device destination for raw databases; logs are not DB files.
// No implicit path, directory creation, capacity or rotation retention exists.
// The final path and sidecar must be regular non-symlink files. A persistent
// path+'.lock' file holds an exclusive advisory lock for this sink's lifetime.
// Only one sink/process may own that path. Do not externally modify its files.
//
// Names are path, path+'.1' (newest), ..., path+'.(max_files-1)'. A record larger
// than max_file_bytes is rejected intact. Rotation/write failure is sticky for
// that sink until it is recreated. Flush syncs file contents and directory;
// ordinary Log does not promise crash durability. Rotation is not an atomic
// multi-file transaction and may lose old diagnostics across a process crash.
Status CreateRotatingFileLogger(const FileLoggerOptions&, std::shared_ptr<Logger>* output);

} // namespace axiom
