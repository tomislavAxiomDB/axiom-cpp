#include "service.h"
#include "axiom/statistics.h"
#include "background_error_fixture.h"

#include <grpcpp/grpcpp.h>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace { thread_local bool refuse_sync = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_pwrite(fd, data, size, offset);
}
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (background_fixture::Refuse(fd)) { errno = EIO; return -1; }
    return __real_write(fd, data, size);
}
extern "C" int __wrap_fsync(int fd) {
    if (refuse_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (refuse_sync) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}
namespace axiom {
struct WalDurabilityTestPeer {
    static void Refuse(DB& db) { db.SetWalDurabilityTestHooks([] { refuse_sync = true; }, {}); }
};
}
namespace {
using namespace axiom;
namespace wire = axiom::rpc::v1;
void Require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
Options Fixture() {
    // Isolated directory correctness fixture, never a benchmark profile.
    Options options;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
uint64_t Property(DB& db, const char* name) {
    uint64_t value = UINT64_MAX;
    Require(db.GetIntProperty(name, &value), "missing cold error property"); return value;
}
void Healthy(DB& db) {
    for (const auto* name : {"axiom.wal-error", "axiom.terminal-io-error", "axiom.io-retrying-requests",
                             "axiom.shutdown-in-progress", "axiom.requires-reopen"})
        Require(Property(db, name) == 0, "healthy database inherited error state");
}
// Borrow the databases so every RPC owner is destroyed before the fault
// process exits, without closing or destroying the failed native database.
void ExerciseRpc(DB* db, DB* independent, bool inject) {
    server::ServiceConfig config;
    config.max_active_calls = 4; config.max_request_bytes = 4096; config.max_response_bytes = 65536;
    config.max_batch_operations = 8; config.max_scan_rows = 8; config.max_rpc_duration_ms = 3000;
    config.max_lock_wait_ms = 0;
    server::AxiomService service(*db, config,
        [](const grpc::ServerContext&, std::string_view, server::Access) { return grpc::Status::OK; });
    grpc::ServerBuilder builder;
    int port = 0;
    // Local transport fixture only; the real daemon integration requires mTLS.
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
    builder.RegisterService(&service);
    auto rpc_server = builder.BuildAndStart();
    Require(rpc_server && port, "cannot start health fixture server");
    struct Stop {
        grpc::Server& instance;
        ~Stop() { instance.Shutdown(); instance.Wait(); }
    } stop{*rpc_server};
    auto client = wire::Axiom::NewStub(grpc::CreateChannel("127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
    const auto health = [&] {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
        wire::HealthResponse response;
        Require(client->Health(&context, {}, &response).ok(), "health transport failed");
        return response;
    };
    auto response = health();
    Require(response.ready() && response.outcome().code() == wire::RESULT_OK, "healthy service was not ready");
    WriteOptions writes; writes.sync = true;
    if (inject) {
        WalDurabilityTestPeer::Refuse(*db);
        Require(db->Put(writes, "uncertain", "visible-before-sync").IsIOError(), "sync fault did not fire");
        Require(Property(*db, "axiom.wal-error") == EIO && Property(*db, "axiom.terminal-io-error") == 0,
                "sticky WAL fault was not separately observable");
        Require(db->Put({}, "after-failure", "must-not-commit").IsIOError(), "sticky WAL error admitted another write");
        Require(db->Resume().IsIOError() && Property(*db, "axiom.wal-error") == EIO,
                "Resume cleared sticky WAL failure");
        for (unsigned i = 0; i < 2; ++i) {
            response = health();
            Require(!response.ready() && response.outcome().code() == wire::RESULT_IO_ERROR,
                    "readable catalog hid a durability error or health cleared it");
        }
        StatisticsSnapshot sample; Ok(CollectStatistics(*db, &sample));
        std::string text; Ok(FormatPrometheus(sample, &text));
        Require(sample.wal_error == EIO && text.find("\naxiom_wal_error_errno " + std::to_string(EIO) + "\n") != std::string::npos,
                "WAL failure disappeared from statistics/export");
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
        wire::MetricsResponse metrics;
        Require(client->Metrics(&context, {}, &metrics).ok() && metrics.outcome().code() == wire::RESULT_OK &&
                metrics.prometheus_text().find("\naxiom_wal_error_errno " + std::to_string(EIO) + "\n") != std::string::npos,
                "admin metrics unavailable during WAL error");
        Healthy(*independent); Ok(independent->Put(writes, "other", "durable")); Ok(independent->SyncWAL());
        Ok(independent->Close());
        rpc_server->Shutdown(); rpc_server->Wait();
        return;
    }
    std::vector<uint8_t> bytes;
    Ok(db->Get({}, "uncertain", &bytes));
    Require(std::string(bytes.begin(), bytes.end()) == "visible-before-sync", "recovery changed written bytes");
    Require(db->Get({}, "after-failure", &bytes).IsNotFound(), "rejected write appeared after restart");
    Ok(db->SyncWAL());
    db->BeginShutdown();
    Require(Property(*db, "axiom.shutdown-in-progress") == 1, "close intent was not observable");
    response = health();
    Require(!response.ready() && response.outcome().code() == wire::RESULT_SHUTDOWN_IN_PROGRESS,
            "native close intent left server ready");
    rpc_server->Shutdown(); rpc_server->Wait();
    Ok(db->Close()); Ok(independent->Close());
}
void Exercise(const std::filesystem::path& root, bool inject) {
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(Fixture(), (root / "db").string(), &db));
    Ok(DB::Open(Fixture(), (root / "independent").string(), &independent));
    Healthy(*db); Healthy(*independent);
    ExerciseRpc(db.get(), independent.get(), inject);
    if (inject) {
        // RPC clients, server, builder and service have now been destroyed.
        // Failed fsync still wrote to the OS page cache. Keep the failed DB
        // alive through _exit: reopen remains the native recovery boundary.
        ::_exit(0);
    }
}
void BackgroundReadiness(const std::filesystem::path& root) {
    const auto path = (root / "background").string();
    std::unique_ptr<DB> db;
    Ok(DB::Open(Fixture(), path, &db)); Ok(db->Put({}, "seed", "value"));
    server::ServiceConfig config;
    config.max_active_calls = 4; config.max_request_bytes = 4096; config.max_response_bytes = 65536;
    config.max_batch_operations = 8; config.max_scan_rows = 8; config.max_rpc_duration_ms = 3000;
    config.max_lock_wait_ms = 0;
    server::AxiomService service(*db, config,
        [](const grpc::ServerContext&, std::string_view, server::Access) { return grpc::Status::OK; });
    grpc::ServerBuilder builder;
    int port = 0;
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
    builder.RegisterService(&service);
    auto rpc_server = builder.BuildAndStart();
    Require(rpc_server && port, "cannot start background health fixture");
    struct Stop { grpc::Server& server; ~Stop() { server.Shutdown(); server.Wait(); } } stop{*rpc_server};
    auto client = wire::Axiom::NewStub(grpc::CreateChannel("127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
    const auto health = [&] {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
        wire::HealthResponse response;
        Require(client->Health(&context, {}, &response).ok(), "background health transport failed"); return response;
    };
    Require(health().ready(), "healthy background fixture unready");
    background_fixture::SstWriteFault fault(path);
    auto flushing = std::async(std::launch::async, [&] { return db->Flush(); });
    background_fixture::Drain drain{fault, flushing};
    background_fixture::Wait([&] { return Property(*db, "axiom.background-error") == EIO; }, "background write did not fail");
    Require(db->Resume().code() == Status::Code::kBusy, "health fixture lost retained failed owner");
    auto response = health();
    Require(!response.ready() && response.outcome().code() == wire::RESULT_IO_ERROR,
            "active failed background owner left Health ready");
    fault.Release();
    Require(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready, "health flush did not drain");
    Require(flushing.get().IsIOError(), "health flush cleared retained error");
    Require(Property(*db, "axiom.failed-background-jobs") == 0 &&
            Property(*db, "axiom.io-retrying-requests") == 0, "health fixture still owns failed work");
    response = health();
    Require(!response.ready() && response.outcome().code() == wire::RESULT_IO_ERROR,
            "retry completion incorrectly restored readiness without Resume");
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    wire::MetricsResponse metrics;
    Require(client->Metrics(&context, {}, &metrics).ok() && metrics.outcome().code() == wire::RESULT_OK &&
            metrics.prometheus_text().find("\naxiom_background_error_errno " + std::to_string(EIO) + "\n") != std::string::npos &&
            metrics.prometheus_text().find("\naxiom_failed_background_jobs 0\n") != std::string::npos,
            "latched recovery metrics unavailable or changed state");
    Require(Property(*db, "axiom.background-error") == EIO, "Health/Metrics cleared failure");
    Ok(db->Resume()); Require(health().ready(), "explicit safe Resume did not restore readiness");
    rpc_server->Shutdown(); rpc_server->Wait(); Ok(db->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-server-health-XXXXXX";
    const char* directory = mkdtemp(pattern); if (!directory) return 1;
    const std::filesystem::path root(directory);
    try {
        const auto child = fork(); Require(child >= 0, "fork health fixture");
        if (!child) {
            try { Exercise(root, true); } catch (const std::exception& error) {
                std::cerr << "child: " << error.what() << std::endl; ::_exit(2);
            }
        }
        int status = 0;
        Require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "health fault child failed");
        Exercise(root, false);
        BackgroundReadiness(root);
        std::filesystem::remove_all(root);
        std::cout << "PASS actual WAL failure readiness, error metrics, independent DB isolation and recovery\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " (fixture " << root << ")\n"; return 1;
    }
}
