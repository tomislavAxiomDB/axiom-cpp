#pragma once

#include "axiom.grpc.pb.h"
#include "axiom/db.h"
#include "sessions.h"
#include "transactions.h"
#include "telemetry.h"
#include "logging.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

namespace axiom::server {

enum class Access { Read, Write, Admin, Session, NamespaceAdmin };
using Authorizer = std::function<grpc::Status(
    const grpc::ServerContext&, std::string_view namespace_name, Access)>;
using IdentityResolver = std::function<grpc::Status(const grpc::ServerContext&, std::string*)>;

// Explicit process admission limits, independent of engine Options. All limits
// must be positive, except max_lock_wait_ms may be zero. The daemon must also
// bound gRPC's receive/send sizes: protobuf parsing precedes these handlers.
struct ServiceConfig {
    uint64_t max_active_calls = 0;
    size_t max_request_bytes = 0;
    size_t max_response_bytes = 0;
    uint32_t max_batch_operations = 0; // Also bounds MultiGet key count.
    uint64_t max_scan_rows = 0;
    int64_t max_rpc_duration_ms = 0;
    int64_t max_lock_wait_ms = 0;
};

// DB must outlive this service and every handler. Stop admission, shut down and
// wait for the gRPC server, then close DB. Missing authorization denies all RPCs.
// Deadlines cancel blocked transport writes, but an in-flight engine call is
// only checked at its boundaries and cannot be rolled back by cancellation.
// Response budgets bound output, not DB::Get's allocation of an existing value.
class AxiomService final : public rpc::v1::Axiom::Service {
public:
    AxiomService(DB& database, ServiceConfig config, Authorizer authorize = {},
                 SessionStore* sessions = nullptr, IdentityResolver identity = {},
                 TransactionManager* transactions = nullptr,
                 std::shared_ptr<ServerLogging> logging = nullptr);
    void BeginShutdown() noexcept;
    // Cold collector shared by the authenticated gRPC and HTTPS exporters.
    Status CollectMetrics(std::string*) const;

    grpc::Status OpenSession(grpc::ServerContext*, const rpc::v1::OpenSessionRequest*, rpc::v1::OpenSessionResponse*) override;
    grpc::Status CloseSession(grpc::ServerContext*, const rpc::v1::CloseSessionRequest*, rpc::v1::CloseSessionResponse*) override;
    grpc::Status ListNamespaces(grpc::ServerContext*, const rpc::v1::ListNamespacesRequest*, rpc::v1::ListNamespacesResponse*) override;
    grpc::Status CreateNamespace(grpc::ServerContext*, const rpc::v1::CreateNamespaceRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status DropNamespace(grpc::ServerContext*, const rpc::v1::DropNamespaceRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status BeginTransaction(grpc::ServerContext*, const rpc::v1::BeginTransactionRequest*, rpc::v1::BeginTransactionResponse*) override;
    grpc::Status TransactionGet(grpc::ServerContext*, const rpc::v1::TransactionGetRequest*, rpc::v1::TransactionGetResponse*) override;
    grpc::Status TransactionWrite(grpc::ServerContext*, const rpc::v1::TransactionWriteRequest*, rpc::v1::TransactionWriteResponse*) override;
    grpc::Status TransactionScan(grpc::ServerContext*, const rpc::v1::TransactionScanRequest*, grpc::ServerWriter<rpc::v1::ScanItem>*) override;
    grpc::Status CommitTransaction(grpc::ServerContext*, const rpc::v1::CommitTransactionRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status AbortTransaction(grpc::ServerContext*, const rpc::v1::AbortTransactionRequest*, rpc::v1::AbortTransactionResponse*) override;

    grpc::Status Get(grpc::ServerContext*, const rpc::v1::GetRequest*, rpc::v1::GetResponse*) override;
    grpc::Status Put(grpc::ServerContext*, const rpc::v1::PutRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status Delete(grpc::ServerContext*, const rpc::v1::DeleteRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status DeleteRange(grpc::ServerContext*, const rpc::v1::DeleteRangeRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status Write(grpc::ServerContext*, const rpc::v1::WriteRequest*, rpc::v1::WriteResponse*) override;
    grpc::Status MultiGet(grpc::ServerContext*, const rpc::v1::MultiGetRequest*, rpc::v1::MultiGetResponse*) override;
    grpc::Status Scan(grpc::ServerContext*, const rpc::v1::ScanRequest*, grpc::ServerWriter<rpc::v1::ScanItem>*) override;
    grpc::Status Health(grpc::ServerContext*, const rpc::v1::HealthRequest*, rpc::v1::HealthResponse*) override;
    grpc::Status Metrics(grpc::ServerContext*, const rpc::v1::MetricsRequest*, rpc::v1::MetricsResponse*) override;

private:
    class RequestScope;
    template<class Request, class Response, class Function>
    grpc::Status Unary(grpc::ServerContext*, const Request&, Response*,
                       std::string_view namespace_name, Access, Function&&);
    grpc::Status Authorize(const grpc::ServerContext&, std::string_view, Access);
    grpc::Status Policy(const rpc::v1::WritePolicy&, const RequestScope&, WriteOptions*) const;
    grpc::Status TransactionIdentity(const grpc::ServerContext&, const RequestScope&, std::string*) const;
    grpc::Status RunWrite(grpc::ServerContext&, RequestScope&, const rpc::v1::WritePolicy&,
                          const rpc::v1::RetryToken&, const std::string&, rpc::v1::WriteResponse*,
                          bool&, const std::function<Status(WriteBatch*)>&);
    Status Family(std::string_view name, std::unique_ptr<ColumnFamilyHandle>*) const;
    grpc::Status RunNamespace(grpc::ServerContext&, RequestScope&, const rpc::v1::RetryToken&,
                              NamespaceOperation, std::string_view, uint32_t, uint64_t,
                              rpc::v1::WriteResponse*, bool&);

    DB& db_;
    const ServiceConfig config_;
    Authorizer authorize_;
    SessionStore* sessions_;
    IdentityResolver identity_;
    TransactionManager* transactions_;
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> active_{0};
    std::atomic<uint64_t> admitted_{0};
    std::atomic<uint64_t> rejected_{0};
    const std::shared_ptr<ServerLogging> logging_;
    OperationMetrics operation_metrics_;
};

} // namespace axiom::server
