#include "config.h"
#include "grpc_runtime.h"
#include "axiom/db.h"

#include <grpcpp/grpcpp.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <sys/file.h>
#include <unistd.h>

extern "C" int axiom_grpc_subchannel_lifetime_v1();

namespace {
// Advisory directory lock excludes a second axiomd before recovery or any
// persisted-option mutation. Embedded clients must not open a served database.
class DirectoryLock {
public:
    explicit DirectoryLock(const std::string& directory) {
        fd_ = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd_ < 0) throw std::runtime_error("cannot open database directory for locking: " + std::string(std::strerror(errno)));
        if (flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            close(fd_); fd_ = -1;
            throw std::runtime_error("database directory is locked or cannot be locked: " + std::string(std::strerror(error)));
        }
    }
    ~DirectoryLock() { if (fd_ >= 0) close(fd_); }
    DirectoryLock(const DirectoryLock&) = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;
private:
    int fd_ = -1;
};
void Ok(const axiom::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}
} // namespace

int main(int argc, char** argv) {
    std::shared_ptr<axiom::server::ServerLogging> logging;
    try {
        Ok(axiom::server::ServerLogging::Open({}, &logging));
        if (argc != 3 || (std::string(argv[1]) != "--config" && std::string(argv[1]) != "--check-config")) {
            logging->Event(axiom::LogLevel::Error, "usage", "axiomd --config /absolute/config.json or --check-config /absolute/config.json");
            return 2;
        }
        // Block before any engine or gRPC thread is created. Main owns signal
        // handling; no async signal handler performs allocation or DB work.
        sigset_t signals;
        sigemptyset(&signals); sigaddset(&signals, SIGINT); sigaddset(&signals, SIGTERM);
        sigaddset(&signals, SIGHUP);
        const int mask_error = pthread_sigmask(SIG_BLOCK, &signals, nullptr);
        if (mask_error) throw std::runtime_error("cannot block shutdown signals: " + std::string(std::strerror(mask_error)));
        if (axiom_grpc_subchannel_lifetime_v1() != 1)
            throw std::runtime_error("gRPC runtime lacks the required TLS teardown lifetime fix");
        // Outlive every RPC owner and drain deferred gRPC TLS cleanup before
        // process exit can run OpenSSL's global cleanup. Initialize only after
        // blocking signals, because grpc_init may create worker threads.
        axiom::server::GrpcProcessRuntime grpc_runtime;
        const auto config = axiom::server::LoadConfig(argv[2]);
        auto credentials = axiom::server::Credentials(config);
        const bool check_only = std::string(argv[1]) == "--check-config";
        std::unique_ptr<DirectoryLock> directory_lock;
        if (!check_only) directory_lock = std::make_unique<DirectoryLock>(config.database);
        axiom::Options options;
        // No fallback to defaults and no daemon engine-option overrides. A
        // missing/corrupt record or unavailable callback binding is an error.
        Ok(axiom::LoadOptions(config.database, &options));
        options.create_if_missing = false;
        options.error_if_exists = false;
        if (check_only) {
            logging->Event(axiom::LogLevel::Info, "configuration_valid", "schema, credential files and recorded options loaded; no listener, log file or database opened");
            return 0;
        }
        // The directory lock and configuration checks precede file-sink open.
        // Startup failures retain the bootstrap stderr logger until replacement
        // succeeds. The logger remains alive through every engine destructor.
        std::shared_ptr<axiom::server::ServerLogging> configured_logging;
        Ok(axiom::server::ServerLogging::Open(config.logging, &configured_logging));
        logging = std::move(configured_logging);
        options.logger = logging->engine_logger();
        std::unique_ptr<axiom::DB> database;
        Ok(axiom::DB::Open(options, config.database, &database));
        std::unique_ptr<axiom::server::SessionStore> sessions;
        Ok(axiom::server::SessionStore::Open(*database, config.database, config.sessions, &sessions));
        std::unique_ptr<axiom::server::TransactionManager> transactions;
        Ok(axiom::server::TransactionManager::Open(*database, *sessions, config.transactions, &transactions));
        axiom::server::AxiomService service(*database, config.service,
            axiom::server::CertificateAuthorizer(config), sessions.get(), axiom::server::CertificateIdentity(config), transactions.get(), logging);
        grpc::ServerBuilder builder;
        builder.SetMaxReceiveMessageSize(static_cast<int>(config.service.max_request_bytes));
        builder.SetMaxSendMessageSize(static_cast<int>(config.service.max_response_bytes));
        grpc::ResourceQuota quota;
        quota.Resize(config.grpc_memory_bytes);
        quota.SetMaxThreads(config.grpc_threads);
        builder.SetResourceQuota(quota);
        // One completion queue; worker capacity is explicit configuration.
        builder.SetSyncServerOption(grpc::ServerBuilder::NUM_CQS, 1);
        builder.SetSyncServerOption(grpc::ServerBuilder::MIN_POLLERS, 1);
        builder.SetSyncServerOption(grpc::ServerBuilder::MAX_POLLERS, config.grpc_threads);
        builder.AddListeningPort(config.listen, credentials);
        builder.RegisterService(&service);
        std::unique_ptr<axiom::server::HttpMetrics> metrics_http;
        if (config.metrics_http) Ok(axiom::server::HttpMetrics::Open(*config.metrics_http,
            [&](std::string* text) { return service.CollectMetrics(text); }, &metrics_http));
        auto server = builder.BuildAndStart();
        if (!server) throw std::runtime_error("cannot start authenticated listener");
        logging->Event(axiom::LogLevel::Info, "ready", config.listen);
        int signal_number = 0;
        int signal_error = 0;
        for (;;) {
            signal_error = sigwait(&signals, &signal_number);
            if (signal_error || signal_number != SIGHUP) break;
            try {
                const auto update = axiom::server::LoadLoggingUpdate(argv[2], config);
                Ok(logging->Reconfigure(update));
                logging->Event(axiom::LogLevel::Info, "logging_reloaded", "verbosity and slow-operation threshold applied");
            } catch (const std::exception& error) {
                logging->Event(axiom::LogLevel::Error, "logging_reload_rejected", error.what());
            }
        }
        if (signal_error) logging->Event(axiom::LogLevel::Error, "signal_wait_error", std::strerror(signal_error));
        service.BeginShutdown();
        if (metrics_http) metrics_http->Stop();
        // Wake refused storage I/O before waiting for RPC handlers. This only
        // publishes terminal intent; DB resources remain alive until Close.
        database->BeginShutdown();
        logging->Event(axiom::LogLevel::Info, "draining", "signal " + std::to_string(signal_number));
        server->Shutdown(std::chrono::system_clock::now() + std::chrono::milliseconds(config.shutdown_grace_ms));
        // Expired grace cancels RPC transport, but native calls still finish.
        // Never close the DB while a handler can be using it.
        server->Wait();
        if (metrics_http) metrics_http->Wait();
        const auto closed = database->Close();
        if (!closed.ok()) {
            logging->Event(axiom::LogLevel::Error, "close_failed", closed.ToString());
            return 1;
        }
        logging->Event(axiom::LogLevel::Info, "stopped", "handlers joined and database closed");
        Ok(logging->Flush());
        return signal_error ? 1 : 0;
    } catch (const std::exception& error) {
        if (logging) logging->Event(axiom::LogLevel::Error, "failed", error.what());
        return 1;
    } catch (...) {
        if (logging) logging->Event(axiom::LogLevel::Error, "failed", "unknown fatal error");
        return 1;
    }
}
