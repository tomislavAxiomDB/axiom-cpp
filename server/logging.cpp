#include "logging.h"

#include <nlohmann/json.hpp>
#include <chrono>
#include <limits>
#include <mutex>

namespace axiom::server {
using Json = nlohmann::json;

struct ServerLogging::State {
    std::shared_ptr<Logger> sink;
    std::optional<FileLoggerOptions> file;
    // UINT64_MAX cannot be a valid millisecond-derived nanosecond threshold.
    std::atomic<uint64_t> slow_ns{UINT64_MAX};
    std::atomic<uint64_t> formatting_failures{0};
    std::mutex reconfigure;

    template<class Build>
    Status Emit(LogLevel level, std::string_view component, Build&& build) noexcept {
        if (!sink->Enabled(level)) return {};
        try {
            Json record{{"time_unix_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()},
                {"level", LogLevelName(level)}, {"component", component}};
            build(record);
            // Engine diagnostics can contain arbitrary byte strings. Keep each
            // record valid UTF-8 JSON even when a diagnostic is not UTF-8.
            return sink->Log(level, component, record.dump(-1, ' ', false, Json::error_handler_t::replace));
        } catch (...) {
            formatting_failures.fetch_add(1, std::memory_order_relaxed);
            return {Status::Code::kIOError};
        }
    }
};

class ServerLogging::EngineLogger final : public Logger {
public:
    explicit EngineLogger(std::shared_ptr<State> state)
        : Logger(state->sink->maximum_level()), state_(std::move(state)) {}
private:
    Status Write(LogLevel level, std::string_view component, std::string_view message) override {
        return state_->Emit(level, component, [&](Json& record) { record["message"] = message; });
    }
    Status FlushSink() override { return state_->sink->Flush(); }
    std::shared_ptr<State> state_;
};

ServerLogging::ServerLogging(std::shared_ptr<State> state, std::shared_ptr<Logger> engine)
    : state_(std::move(state)), engine_(std::move(engine)) {}

Status ServerLogging::Open(const LoggingConfig& config, std::shared_ptr<ServerLogging>* output) {
    if (!output) return Status::InvalidArgument("missing server logger output");
    output->reset();
    if (config.slow_operation_ms && *config.slow_operation_ms > std::numeric_limits<uint64_t>::max() / 1000000)
        return Status::InvalidArgument("slow operation threshold is out of range");
    auto state = std::make_shared<State>();
    Status status;
    if (config.file) {
        auto file = *config.file; file.maximum_level = config.level;
        status = CreateRotatingFileLogger(file, &state->sink);
    } else status = CreateStderrLogger(config.level, &state->sink);
    if (!status.ok()) return status;
    state->file = config.file;
    if (config.slow_operation_ms) state->slow_ns.store(*config.slow_operation_ms * 1000000);
    auto engine = std::make_shared<EngineLogger>(state);
    *output = std::shared_ptr<ServerLogging>(new ServerLogging(std::move(state), std::move(engine)));
    return {};
}

void ServerLogging::Event(LogLevel level, std::string_view event, std::string_view detail) noexcept {
    (void)state_->Emit(level, "axiomd", [&](Json& record) { record["event"] = event; record["detail"] = detail; });
}
void ServerLogging::SlowOperation(Command command, uint64_t elapsed, bool transport, bool engine) noexcept {
    const uint64_t threshold = state_->slow_ns.load(std::memory_order_relaxed);
    if (threshold == UINT64_MAX || elapsed < threshold) return;
    (void)state_->Emit(LogLevel::Info, "axiomd", [&](Json& record) {
        record["event"] = "slow_operation"; record["command"] = CommandName(command);
        record["elapsed_ns"] = elapsed; record["transport_failure"] = transport; record["engine_failure"] = engine;
    });
}
void ServerLogging::Completed(void* owner, Command command, uint64_t elapsed, bool transport, bool engine) noexcept {
    if (owner) static_cast<ServerLogging*>(owner)->SlowOperation(command, elapsed, transport, engine);
}
uint64_t ServerLogging::failure_count() const noexcept {
    return state_->sink->failure_count() + state_->formatting_failures.load(std::memory_order_relaxed);
}
Status ServerLogging::Flush() noexcept { return state_->sink->Flush(); }
Status ServerLogging::Reconfigure(const LoggingConfig& config) {
    if (static_cast<unsigned>(config.level) > static_cast<unsigned>(LogLevel::Trace) ||
        (config.slow_operation_ms && *config.slow_operation_ms > UINT64_MAX / 1000000))
        return Status::InvalidArgument("invalid runtime logging setting");
    if (bool(config.file) != bool(state_->file) || (config.file &&
        (config.file->path != state_->file->path ||
         config.file->max_file_bytes != state_->file->max_file_bytes ||
         config.file->max_files != state_->file->max_files)))
        return Status::InvalidArgument("logging sink or retention change requires restart");
    // All fallible validation precedes publication. These atomic updates do not
    // reopen files, lose ownership, or touch the database's configuration.
    std::lock_guard<std::mutex> lock(state_->reconfigure);
    (void)state_->sink->SetMaximumLevel(config.level);
    (void)engine_->SetMaximumLevel(config.level);
    state_->slow_ns.store(config.slow_operation_ms ? *config.slow_operation_ms * 1000000 : UINT64_MAX,
                          std::memory_order_relaxed);
    return {};
}

} // namespace axiom::server
