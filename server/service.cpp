#include "service.h"

#include "axiom/statistics.h"
#include <grpcpp/alarm.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace axiom::server {
namespace {
namespace wire = rpc::v1;
using SteadyClock = std::chrono::steady_clock;
using SystemClock = std::chrono::system_clock;
template<class Request> struct RequestCommand;
#define AXIOM_RPC_COMMAND(Name) template<> struct RequestCommand<wire::Name##Request> { static constexpr Command value = Command::Name; };
AXIOM_RPC_COMMAND(OpenSession)
AXIOM_RPC_COMMAND(CloseSession)
AXIOM_RPC_COMMAND(ListNamespaces)
AXIOM_RPC_COMMAND(CreateNamespace)
AXIOM_RPC_COMMAND(DropNamespace)
AXIOM_RPC_COMMAND(BeginTransaction)
AXIOM_RPC_COMMAND(TransactionGet)
AXIOM_RPC_COMMAND(TransactionWrite)
AXIOM_RPC_COMMAND(CommitTransaction)
AXIOM_RPC_COMMAND(AbortTransaction)
AXIOM_RPC_COMMAND(Get)
AXIOM_RPC_COMMAND(Put)
AXIOM_RPC_COMMAND(Delete)
AXIOM_RPC_COMMAND(DeleteRange)
AXIOM_RPC_COMMAND(Write)
AXIOM_RPC_COMMAND(MultiGet)
AXIOM_RPC_COMMAND(Health)
AXIOM_RPC_COMMAND(Metrics)
#undef AXIOM_RPC_COMMAND

std::string_view Namespace(std::string_view name) {
    return name.empty() ? std::string_view("default") : name;
}

void SetOutcome(const Status& status, wire::Outcome* output, bool submitted = false) {
    // Keep this exhaustive: engine codes are not gRPC status codes.
    switch (status.code()) {
    case Status::Code::kOk: output->set_code(wire::RESULT_OK); break;
    case Status::Code::kNotFound: output->set_code(wire::RESULT_NOT_FOUND); break;
    case Status::Code::kCorruption: output->set_code(wire::RESULT_CORRUPTION); break;
    case Status::Code::kIOError: output->set_code(wire::RESULT_IO_ERROR); break;
    case Status::Code::kInvalidArgument: output->set_code(wire::RESULT_INVALID_ARGUMENT); break;
    case Status::Code::kBusy: output->set_code(wire::RESULT_BUSY); break;
    case Status::Code::kTimedOut: output->set_code(wire::RESULT_TIMED_OUT); break;
    case Status::Code::kAborted: output->set_code(wire::RESULT_ABORTED); break;
    case Status::Code::kIncomplete: output->set_code(wire::RESULT_INCOMPLETE); break;
    case Status::Code::kShutdownInProgress: output->set_code(wire::RESULT_SHUTDOWN_IN_PROGRESS); break;
    case Status::Code::kNotSupported: output->set_code(wire::RESULT_NOT_SUPPORTED); break;
    }
    output->set_message(status.message());
    output->set_outcome_uncertain(submitted &&
        (status.code() == Status::Code::kIOError || status.code() == Status::Code::kIncomplete));
}

grpc::Status Invalid(const char* message) {
    return {grpc::StatusCode::INVALID_ARGUMENT, message};
}

grpc::Status Exhausted(const char* message) {
    return {grpc::StatusCode::RESOURCE_EXHAUSTED, message};
}

void MarkUncertain(grpc::ServerContext& context, bool submitted) noexcept {
    // Transport failure already means an uncertain write to the client. This
    // diagnostic is best effort, including when allocation itself has failed.
    try {
        if (submitted) context.AddTrailingMetadata("axiom-write-outcome", "unknown");
    } catch (...) {}
}

template<class Function>
grpc::Status RpcBoundary(grpc::ServerContext& context, const bool& submitted,
                         Function&& function) noexcept {
    // Even diagnostic construction in an inner catch can fail. These final
    // fallbacks carry empty strings, so reporting allocation failure does not
    // need to allocate another message. Never let an exception enter gRPC.
    try { return function(); }
    catch (const std::bad_alloc&) {
        MarkUncertain(context, submitted);
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, {}};
    } catch (...) {
        MarkUncertain(context, submitted);
        return {grpc::StatusCode::INTERNAL, {}};
    }
}

// Stable semantic encoding, independent of protobuf serializer field order.
// This version and every length are explicit; no engine CF ids enter a receipt.
void CanonicalNumber(std::string& out, uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) out.push_back(static_cast<char>(value >> shift));
}
void CanonicalBytes(std::string& out, std::string_view value) {
    CanonicalNumber(out, value.size()); out.append(value.data(), value.size());
}
std::string CanonicalStart(unsigned char operation, std::string_view name, const wire::WritePolicy& policy) {
    std::string out("axiom.retry.v1");
    out.push_back(static_cast<char>(operation));
    CanonicalBytes(out, Namespace(name));
    out.push_back(static_cast<char>(policy.durability()));
    out.push_back(policy.no_slowdown() ? 1 : 0);
    return out;
}

bool ValidRange(const std::string& begin, const std::string& end) {
    return Slice(begin).compare(Slice(end)) < 0;
}
} // namespace

class AxiomService::RequestScope {
public:
    RequestScope(AxiomService& service, grpc::ServerContext& context,
                 size_t request_bytes, bool allow_stopping = false)
        : service_(service), context_(context), allow_stopping_(allow_stopping),
          deadline_(SteadyClock::now() + std::chrono::milliseconds(service.config_.max_rpc_duration_ms)),
          timer_state_(std::make_shared<TimerState>()) {
        if (request_bytes > service_.config_.max_request_bytes) {
            Reject(Exhausted("request exceeds configured byte limit"));
            return;
        }
        status_ = Check();
        if (!status_.ok()) {
            service_.rejected_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        uint64_t current = service_.active_.load(std::memory_order_relaxed);
        do {
            if (current >= service_.config_.max_active_calls) {
                Reject(Exhausted("server request capacity is exhausted"));
                return;
            }
        } while (!service_.active_.compare_exchange_weak(
            current, current + 1, std::memory_order_acq_rel, std::memory_order_relaxed));
        admitted_ = true;
        service_.admitted_.fetch_add(1, std::memory_order_relaxed);
        timer_state_->context = &context_;
        try {
            // A transport deadline is essential for a stream whose peer stops
            // reading. The callback owns only detached timer state, never DB or
            // service. Locking makes return/destruction safe against expiry.
            alarm_.Set(gpr_time_add(gpr_now(GPR_CLOCK_MONOTONIC),
                       gpr_time_from_millis(service.config_.max_rpc_duration_ms, GPR_TIMESPAN)),
                [state = timer_state_](bool expired) {
                    if (!expired) return;
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->expired.store(true, std::memory_order_release);
                    if (state->context) state->context->TryCancel();
                });
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(timer_state_->mutex);
                timer_state_->context = nullptr;
            }
            admitted_ = false;
            service_.active_.fetch_sub(1, std::memory_order_release);
            throw;
        }
    }

    ~RequestScope() {
        {
            std::lock_guard<std::mutex> lock(timer_state_->mutex);
            timer_state_->context = nullptr;
        }
        if (admitted_) alarm_.Cancel();
        if (admitted_) service_.active_.fetch_sub(1, std::memory_order_release);
    }

    grpc::Status status() const { return status_; }

    grpc::Status Finish(grpc::Status status) {
        // Serialize the final status decision with timer cancellation. Once we
        // decide on OK the callback cannot subsequently cancel this context.
        {
            std::lock_guard<std::mutex> lock(timer_state_->mutex);
            if (status.ok()) status = Check();
            timer_state_->context = nullptr;
        }
        if (admitted_) alarm_.Cancel();
        return status;
    }

    grpc::Status Check() const {
        if (timer_state_->expired.load(std::memory_order_acquire) ||
            SteadyClock::now() >= deadline_ || SystemClock::now() >= context_.deadline())
            return {grpc::StatusCode::DEADLINE_EXCEEDED, "request deadline exceeded"};
        if (context_.IsCancelled()) return {grpc::StatusCode::CANCELLED, "request cancelled"};
        if (!allow_stopping_ && service_.stopping_.load(std::memory_order_acquire))
            return {grpc::StatusCode::UNAVAILABLE, "server is shutting down"};
        return grpc::Status::OK;
    }

    int64_t RemainingMillis() const {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline_ - SteadyClock::now()).count();
        const auto client_remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            context_.deadline() - SystemClock::now()).count();
        return std::max<int64_t>(0, std::min<int64_t>(remaining, client_remaining));
    }

private:
    struct TimerState {
        std::mutex mutex;
        grpc::ServerContext* context = nullptr;
        std::atomic<bool> expired{false};
    };
    void Reject(grpc::Status status) {
        status_ = std::move(status);
        service_.rejected_.fetch_add(1, std::memory_order_relaxed);
    }
    AxiomService& service_;
    grpc::ServerContext& context_;
    bool allow_stopping_;
    SteadyClock::time_point deadline_;
    std::shared_ptr<TimerState> timer_state_;
    grpc::Alarm alarm_;
    grpc::Status status_;
    bool admitted_ = false;
};

AxiomService::AxiomService(DB& database, ServiceConfig config, Authorizer authorize,
                           SessionStore* sessions, IdentityResolver identity, TransactionManager* transactions,
                           std::shared_ptr<ServerLogging> logging)
    : db_(database), config_(config), authorize_(std::move(authorize)),
      sessions_(sessions), identity_(std::move(identity)), transactions_(transactions), logging_(std::move(logging)),
      operation_metrics_(logging_ ? &ServerLogging::Completed : nullptr, logging_.get()) {
    if (!config_.max_active_calls || !config_.max_request_bytes || !config_.max_response_bytes ||
        !config_.max_batch_operations || !config_.max_scan_rows || config_.max_rpc_duration_ms <= 0 ||
        config_.max_lock_wait_ms < 0)
        throw std::invalid_argument("all server capacities must be explicit and positive; lock wait may be zero");
    const auto max_duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        SteadyClock::duration::max() - SteadyClock::now().time_since_epoch()).count();
    if (config_.max_rpc_duration_ms > max_duration)
        throw std::invalid_argument("server RPC duration exceeds clock range");
}

void AxiomService::BeginShutdown() noexcept {
    stopping_.store(true, std::memory_order_release);
    if (transactions_) transactions_->Stop();
    if (sessions_) sessions_->Stop();
}

grpc::Status AxiomService::Authorize(const grpc::ServerContext& context,
                                    std::string_view name, Access access) {
    if (SessionStore::IsInternalNamespace(Namespace(name))) {
        rejected_.fetch_add(1, std::memory_order_relaxed);
        return {grpc::StatusCode::PERMISSION_DENIED, "server metadata namespace is reserved"};
    }
    auto status = authorize_ ? authorize_(context, Namespace(name), access) :
        grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "no authorizer configured");
    if (!status.ok()) rejected_.fetch_add(1, std::memory_order_relaxed);
    return status;
}

Status AxiomService::Family(std::string_view name,
                            std::unique_ptr<ColumnFamilyHandle>* handle) const {
    return db_.GetColumnFamily(Slice(Namespace(name)), handle);
}

grpc::Status AxiomService::Policy(const wire::WritePolicy& policy,
                                 const RequestScope& scope, WriteOptions* options) const {
    if (policy.durability() != wire::DURABILITY_ASYNC && policy.durability() != wire::DURABILITY_SYNC)
        return Invalid("write durability must explicitly be ASYNC or SYNC");
    options->sync = policy.durability() == wire::DURABILITY_SYNC;
    options->no_slowdown = policy.no_slowdown();
    options->lock_timeout_ms = std::min(config_.max_lock_wait_ms, scope.RemainingMillis());
    return grpc::Status::OK;
}

grpc::Status AxiomService::TransactionIdentity(const grpc::ServerContext& context,
                                               const RequestScope& scope, std::string* principal) const {
    if (!transactions_) return {grpc::StatusCode::UNAVAILABLE, "transaction manager unavailable"};
    const auto status = identity_ ? identity_(context, principal) :
        grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "authenticated identity resolver required");
    return status.ok() ? scope.Check() : status;
}

template<class Request, class Response, class Function>
grpc::Status AxiomService::Unary(grpc::ServerContext* context, const Request& request,
                                 Response* response, std::string_view name, Access access,
                                 Function&& function) {
    OperationTimer timer(operation_metrics_, RequestCommand<Request>::value);
    bool submitted = false;
    auto result = RpcBoundary(*context, submitted, [&]() -> grpc::Status {
    std::unique_ptr<RequestScope> scope;
    auto finish = [&](grpc::Status status) {
        if (scope) status = scope->Finish(std::move(status));
        if (!status.ok()) MarkUncertain(*context, submitted);
        return status;
    };
    try {
        auto status = Authorize(*context, name, access);
        if (!status.ok()) return status;
        scope = std::make_unique<RequestScope>(*this, *context, request.ByteSizeLong(),
                                               std::is_same_v<Request, wire::HealthRequest>);
        if (!scope->status().ok()) return finish(scope->status());
        status = function(*scope, submitted);
        if (status.ok()) status = scope->Check();
        if (!status.ok()) return finish(std::move(status));
        if (response->ByteSizeLong() > config_.max_response_bytes) {
            response->Clear();
            return finish(Exhausted("response exceeds configured byte limit"));
        }
        return finish(grpc::Status::OK);
    } catch (const std::bad_alloc&) {
        return finish(Exhausted("server allocation failed"));
    } catch (const std::system_error& error) {
        response->Clear();
        SetOutcome(Status::FromError(error.code()), response->mutable_outcome(), submitted);
        // An exception after submission offers no reliable rollback evidence.
        if (submitted) response->mutable_outcome()->set_outcome_uncertain(true);
        if (response->ByteSizeLong() > config_.max_response_bytes) {
            response->Clear();
            return finish(Exhausted("response exceeds configured byte limit"));
        }
        return finish(grpc::Status::OK);
    } catch (const std::exception&) {
        return finish({grpc::StatusCode::INTERNAL, "unhandled server exception"});
    } catch (...) {
        return finish({grpc::StatusCode::INTERNAL, "unhandled server failure"});
    }
    });
    timer.Finish(result.ok(), result.ok() && response->outcome().code() != wire::RESULT_OK);
    return result;
}

grpc::Status AxiomService::Get(grpc::ServerContext* context, const wire::GetRequest* request,
                               wire::GetResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Read,
        [&](RequestScope& scope, bool&) {
            std::unique_ptr<ColumnFamilyHandle> family;
            auto result = Family(request->namespace_name(), &family);
            if (!result.ok()) { SetOutcome(result, response->mutable_outcome()); return grpc::Status::OK; }
            auto check = scope.Check();
            if (!check.ok()) return check;
            std::vector<uint8_t> value;
            uint64_t sequence = 0;
            result = db_.GetWithSeq({}, *family, Slice(request->key()), &value, &sequence);
            SetOutcome(result, response->mutable_outcome());
            if (result.ok()) {
                if (value.size() > config_.max_response_bytes) return Exhausted("value exceeds response byte limit");
                if (!value.empty()) response->set_value(value.data(), value.size());
                response->set_sequence(sequence);
            }
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::RunWrite(grpc::ServerContext& context, RequestScope& scope,
                                    const wire::WritePolicy& policy, const wire::RetryToken& token,
                                    const std::string& canonical, wire::WriteResponse* response,
                                    bool& submitted, const std::function<Status(WriteBatch*)>& mutation) {
    WriteOptions options;
    auto check = Policy(policy, scope, &options);
    if (!check.ok()) return check;
    if (token.session_id().empty() || !token.request_number())
        return Invalid("writes require a registered session and a positive request number");
    if (!sessions_) return {grpc::StatusCode::UNAVAILABLE, "session store unavailable"};
    std::string principal;
    check = identity_ ? identity_(context, &principal) :
        grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "authenticated identity resolver required");
    if (!check.ok()) return check;
    check = scope.Check();
    if (!check.ok()) return check;
    grpc::Status boundary;
    auto build = [&](WriteBatch* batch) -> Status {
        boundary = scope.Check();
        if (!boundary.ok()) return Status::Aborted("request ended before mutation construction");
        auto status = mutation(batch);
        if (status.ok()) {
            boundary = scope.Check();
            if (!boundary.ok()) return Status::Aborted("request ended before submission");
        }
        return status;
    };
    submitted = true; // Conservatively preserve uncertainty if storage throws.
    SessionResult result;
    const auto status = sessions_->Execute(principal, token.session_id(), token.request_number(),
                                          canonical, options, build, &result);
    SetOutcome(status, response->mutable_outcome(), true);
    response->mutable_outcome()->set_outcome_uncertain(result.outcome_uncertain);
    response->set_replayed(result.replayed);
    return boundary.ok() ? grpc::Status::OK : boundary;
}

grpc::Status AxiomService::ListNamespaces(grpc::ServerContext* context,
                                         const wire::ListNamespacesRequest* request,
                                         wire::ListNamespacesResponse* response) {
    return Unary(context, *request, response, {}, Access::NamespaceAdmin,
        [&](RequestScope& scope, bool&) {
            if (!request->limit()) return Invalid("namespace listing requires a positive limit");
            if (request->limit() > config_.max_scan_rows) return Exhausted("namespace listing exceeds row limit");
            std::vector<ColumnFamilyDescriptor> families;
            const auto status = db_.ListColumnFamilies(&families);
            SetOutcome(status, response->mutable_outcome());
            if (!status.ok()) return grpc::Status::OK;
            size_t used = response->ByteSizeLong();
            if (used > config_.max_response_bytes) return Exhausted("namespace response exceeds byte limit");
            uint32_t last = 0;
            bool more = false;
            for (const auto& family : families) {
                if (SessionStore::IsInternalNamespace(family.name) ||
                    (request->has_after_id() && family.id <= request->after_id())) continue;
                auto check = scope.Check(); if (!check.ok()) return check;
                if (static_cast<uint64_t>(response->namespaces_size()) == request->limit()) { more = true; break; }
                // Measure one encoded row and its possible cursor, keeping the
                // response bound without repeatedly traversing earlier rows.
                wire::ListNamespacesResponse row, cursor;
                auto* item = row.add_namespaces();
                item->set_name(family.name); item->set_id(family.id);
                cursor.set_next_after_id(family.id);
                const auto bytes = row.ByteSizeLong(), cursor_bytes = cursor.ByteSizeLong();
                if (bytes > config_.max_response_bytes - used ||
                    cursor_bytes > config_.max_response_bytes - used - bytes) {
                    if (!response->namespaces_size()) return Exhausted("namespace entry exceeds response byte limit");
                    more = true; break;
                }
                *response->add_namespaces() = std::move(*item);
                used += bytes; last = family.id;
            }
            if (more) response->set_next_after_id(last);
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::RunNamespace(grpc::ServerContext& context, RequestScope& scope,
                                       const wire::RetryToken& token, NamespaceOperation operation,
                                       std::string_view name, uint32_t expected_id, uint64_t ttl,
                                       wire::WriteResponse* response, bool& submitted) {
    if (token.session_id().empty() || !token.request_number())
        return Invalid("namespace commands require a registered session and positive request number");
    if (!sessions_) return {grpc::StatusCode::UNAVAILABLE, "session store unavailable"};
    std::string principal;
    auto check = identity_ ? identity_(context, &principal) :
        grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "authenticated identity resolver required");
    if (!check.ok()) return check;
    check = scope.Check(); if (!check.ok()) return check;
    submitted = true;
    SessionResult result;
    const auto status = sessions_->ExecuteNamespace(principal, token.session_id(), token.request_number(),
        operation, name, expected_id, ttl, &result);
    SetOutcome(status, response->mutable_outcome(), true);
    response->mutable_outcome()->set_outcome_uncertain(result.outcome_uncertain);
    response->set_replayed(result.replayed);
    return grpc::Status::OK;
}

grpc::Status AxiomService::CreateNamespace(grpc::ServerContext* context,
                                          const wire::CreateNamespaceRequest* request,
                                          wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::NamespaceAdmin,
        [&](RequestScope& scope, bool& submitted) {
            return RunNamespace(*context, scope, request->retry(), NamespaceOperation::Create,
                request->namespace_name(), 0, request->ttl_seconds(), response, submitted);
        });
}

grpc::Status AxiomService::DropNamespace(grpc::ServerContext* context,
                                        const wire::DropNamespaceRequest* request,
                                        wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::NamespaceAdmin,
        [&](RequestScope& scope, bool& submitted) {
            return RunNamespace(*context, scope, request->retry(), NamespaceOperation::Drop,
                request->namespace_name(), request->expected_id(), 0, response, submitted);
        });
}

grpc::Status AxiomService::OpenSession(grpc::ServerContext* context, const wire::OpenSessionRequest* request,
                                       wire::OpenSessionResponse* response) {
    return Unary(context, *request, response, {}, Access::Session,
        [&](RequestScope& scope, bool& submitted) {
            if (!sessions_) return grpc::Status(grpc::StatusCode::UNAVAILABLE, "session store unavailable");
            std::string principal;
            auto check = identity_ ? identity_(*context, &principal) :
                grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "authenticated identity resolver required");
            if (!check.ok()) return check;
            check = scope.Check(); if (!check.ok()) return check;
            SessionInfo session;
            submitted = true;
            const auto status = sessions_->Create(principal, request->lifetime_ms(), &session);
            SetOutcome(status, response->mutable_outcome(), true);
            response->set_server_api_version(3);
            if (status.ok()) {
                response->set_session_id(session.id);
                response->set_expires_unix_ms(session.expires_unix_ms);
            }
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::CloseSession(grpc::ServerContext* context, const wire::CloseSessionRequest* request,
                                        wire::CloseSessionResponse* response) {
    return Unary(context, *request, response, {}, Access::Session,
        [&](RequestScope& scope, bool& submitted) {
            if (!sessions_) return grpc::Status(grpc::StatusCode::UNAVAILABLE, "session store unavailable");
            std::string principal;
            auto check = identity_ ? identity_(*context, &principal) :
                grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "authenticated identity resolver required");
            if (!check.ok()) return check;
            check = scope.Check(); if (!check.ok()) return check;
            submitted = true;
            const auto status = sessions_->Close(principal, request->session_id());
            SetOutcome(status, response->mutable_outcome(), true);
            if (status.ok() && transactions_) transactions_->SweepExpired();
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::BeginTransaction(grpc::ServerContext* context, const wire::BeginTransactionRequest* request,
                                            wire::BeginTransactionResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Write,
        [&](RequestScope& scope, bool&) {
            std::string principal;
            auto check = TransactionIdentity(*context, scope, &principal);
            if (!check.ok()) return check;
            WriteOptions writes;
            check = Policy(request->policy(), scope, &writes);
            if (!check.ok()) return check;
            if (request->mode() != wire::TRANSACTION_OPTIMISTIC && request->mode() != wire::TRANSACTION_PESSIMISTIC)
                return Invalid("transaction mode must explicitly be OPTIMISTIC or PESSIMISTIC");
            if (request->lock_wait_ms() > static_cast<uint64_t>(config_.max_lock_wait_ms))
                return Invalid("transaction lock wait exceeds server limit");
            TransactionOptions options;
            options.mode = request->mode() == wire::TRANSACTION_OPTIMISTIC ?
                TransactionOptions::Mode::kOptimistic : TransactionOptions::Mode::kPessimistic;
            options.serializable = request->serializable();
            options.lock_timeout_ms = static_cast<int64_t>(request->lock_wait_ms());
            writes.lock_timeout_ms = std::min(writes.lock_timeout_ms, options.lock_timeout_ms);
            TransactionInfo info;
            const auto status = transactions_->Begin(principal, request->session_id(), request->namespace_name(),
                                                      writes, options, &info);
            SetOutcome(status, response->mutable_outcome());
            if (status.ok()) response->set_transaction_id(info.id);
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::TransactionGet(grpc::ServerContext* context, const wire::TransactionGetRequest* request,
                                          wire::TransactionGetResponse* response) {
    const auto& ref = request->transaction();
    return Unary(context, *request, response, ref.namespace_name(), request->for_update() ? Access::Write : Access::Read,
        [&](RequestScope& scope, bool&) {
            std::string principal;
            auto check = TransactionIdentity(*context, scope, &principal);
            if (!check.ok()) return check;
            std::vector<uint8_t> value;
            const auto status = transactions_->Get(principal, ref.session_id(), ref.transaction_id(), ref.namespace_name(),
                                                    Slice(request->key()), request->for_update(), &value);
            SetOutcome(status, response->mutable_outcome());
            if (status.ok()) {
                if (value.size() > config_.max_response_bytes) return Exhausted("transaction value exceeds response byte limit");
                if (!value.empty()) response->set_value(value.data(), value.size());
            }
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::TransactionWrite(grpc::ServerContext* context, const wire::TransactionWriteRequest* request,
                                            wire::TransactionWriteResponse* response) {
    const auto& ref = request->transaction();
    return Unary(context, *request, response, ref.namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            std::string principal;
            auto check = TransactionIdentity(*context, scope, &principal);
            if (!check.ok()) return check;
            TransactionMutation kind;
            switch (request->kind()) {
            case wire::TRANSACTION_PUT: kind = TransactionMutation::Put; break;
            case wire::TRANSACTION_DELETE:
                if (!request->value().empty()) return Invalid("transaction DELETE cannot contain a value");
                kind = TransactionMutation::Delete; break;
            case wire::TRANSACTION_INSERT: kind = TransactionMutation::Insert; break;
            case wire::TRANSACTION_MERGE: kind = TransactionMutation::Merge; break;
            default: return Invalid("transaction mutation kind is required");
            }
            if (!request->operation_number()) return Invalid("transaction operation number must be positive");
            TransactionWriteResult result;
            submitted = true; // A lost staging reply is resolved using this operation number.
            const auto status = transactions_->Write(principal, ref.session_id(), ref.transaction_id(), ref.namespace_name(),
                request->operation_number(), kind, Slice(request->key()), Slice(request->value()), &result);
            SetOutcome(status, response->mutable_outcome());
            response->set_replayed(result.replayed);
            response->set_operation_recorded(result.recorded);
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::CommitTransaction(grpc::ServerContext* context, const wire::CommitTransactionRequest* request,
                                             wire::WriteResponse* response) {
    const auto& ref = request->transaction();
    return Unary(context, *request, response, ref.namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            std::string principal;
            auto check = TransactionIdentity(*context, scope, &principal);
            if (!check.ok()) return check;
            WriteOptions writes;
            check = Policy(request->policy(), scope, &writes);
            if (!check.ok()) return check;
            if (!request->request_number()) return Invalid("commit requires a positive session request number");
            SessionResult result;
            submitted = true;
            const auto status = transactions_->Commit(principal, ref.session_id(), ref.transaction_id(), ref.namespace_name(),
                                                       request->request_number(), writes, &result);
            SetOutcome(status, response->mutable_outcome(), true);
            response->mutable_outcome()->set_outcome_uncertain(result.outcome_uncertain);
            response->set_replayed(result.replayed);
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::AbortTransaction(grpc::ServerContext* context, const wire::AbortTransactionRequest* request,
                                            wire::AbortTransactionResponse* response) {
    const auto& ref = request->transaction();
    return Unary(context, *request, response, ref.namespace_name(), Access::Read,
        [&](RequestScope& scope, bool&) {
            std::string principal;
            auto check = TransactionIdentity(*context, scope, &principal);
            if (!check.ok()) return check;
            SetOutcome(transactions_->Abort(principal, ref.session_id(), ref.transaction_id(), ref.namespace_name()),
                       response->mutable_outcome());
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::TransactionScan(grpc::ServerContext* context, const wire::TransactionScanRequest* request,
                                           grpc::ServerWriter<wire::ScanItem>* writer) {
    OperationTimer timer(operation_metrics_, Command::TransactionScan);
    bool engine_failure = false;
    auto result_status = RpcBoundary(*context, false, [&]() -> grpc::Status {
        const auto& ref = request->transaction();
        auto check = Authorize(*context, ref.namespace_name(), Access::Read);
        if (!check.ok()) return check;
        RequestScope scope(*this, *context, request->ByteSizeLong());
        if (!scope.status().ok()) return scope.status();
        std::string principal;
        check = TransactionIdentity(*context, scope, &principal);
        if (!check.ok()) return scope.Finish(check);
        if (!request->limit()) return Invalid("transaction scan requires a positive row limit");
        if (request->limit() > config_.max_scan_rows) return Exhausted("transaction scan exceeds row limit");
        if (request->has_begin() && request->has_end() && !ValidRange(request->begin(), request->end()))
            return Invalid("transaction scan begin must sort before end");
        TransactionScanOptions options;
        if (request->has_begin()) options.begin = request->begin();
        if (request->has_end()) options.end = request->end();
        options.reverse = request->reverse(); options.limit = request->limit();
        options.max_response_bytes = config_.max_response_bytes;
        size_t emitted_bytes = 0;
        grpc::Status transport;
        auto emit = [&](const wire::ScanItem& item) -> bool {
            transport = scope.Check();
            if (!transport.ok()) return false;
            const auto bytes = item.ByteSizeLong();
            if (bytes > config_.max_response_bytes - emitted_bytes) {
                transport = Exhausted("transaction scan exceeds cumulative response byte limit"); return false;
            }
            if (!writer->Write(item)) {
                transport = scope.Check();
                if (transport.ok()) transport = {grpc::StatusCode::CANCELLED, "transaction scan stream closed"};
                return false;
            }
            emitted_bytes += bytes;
            transport = scope.Check(); return transport.ok();
        };
        TransactionScanResult result;
        const auto status = transactions_->Scan(principal, ref.session_id(), ref.transaction_id(), ref.namespace_name(), options,
            [&](Slice key, Slice value) -> Status {
                wire::ScanItem item;
                item.mutable_record()->set_key(key.data(), key.size());
                item.mutable_record()->set_value(value.data(), value.size());
                return emit(item) ? Status{} : Status::Aborted("transaction scan transport ended");
            }, &result);
        if (!transport.ok()) return scope.Finish(transport);
        wire::ScanItem summary;
        engine_failure = !status.ok();
        SetOutcome(status, summary.mutable_summary()->mutable_outcome());
        summary.mutable_summary()->set_rows(result.rows);
        summary.mutable_summary()->set_limit_reached(result.limit_reached);
        emit(summary);
        return scope.Finish(transport);
    });
    timer.Finish(result_status.ok(), result_status.ok() && engine_failure);
    return result_status;
}

grpc::Status AxiomService::Put(grpc::ServerContext* context, const wire::PutRequest* request,
                               wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            auto canonical = CanonicalStart(1, request->namespace_name(), request->policy());
            CanonicalBytes(canonical, request->key()); CanonicalBytes(canonical, request->value());
            return RunWrite(*context, scope, request->policy(), request->retry(), canonical, response, submitted,
                [&](WriteBatch* batch) {
                    std::unique_ptr<ColumnFamilyHandle> family;
                    auto status = Family(request->namespace_name(), &family);
                    return status.ok() ? batch->Put(*family, Slice(request->key()), Slice(request->value())) : status;
                });
        });
}

grpc::Status AxiomService::Delete(grpc::ServerContext* context, const wire::DeleteRequest* request,
                                  wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            auto canonical = CanonicalStart(2, request->namespace_name(), request->policy());
            CanonicalBytes(canonical, request->key());
            return RunWrite(*context, scope, request->policy(), request->retry(), canonical, response, submitted,
                [&](WriteBatch* batch) {
                    std::unique_ptr<ColumnFamilyHandle> family;
                    auto status = Family(request->namespace_name(), &family);
                    return status.ok() ? batch->Delete(*family, Slice(request->key())) : status;
                });
        });
}

grpc::Status AxiomService::DeleteRange(grpc::ServerContext* context, const wire::DeleteRangeRequest* request,
                                       wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            if (!ValidRange(request->begin(), request->end())) return Invalid("range begin must sort before end");
            auto canonical = CanonicalStart(3, request->namespace_name(), request->policy());
            CanonicalBytes(canonical, request->begin()); CanonicalBytes(canonical, request->end());
            return RunWrite(*context, scope, request->policy(), request->retry(), canonical, response, submitted,
                [&](WriteBatch* batch) {
                    std::unique_ptr<ColumnFamilyHandle> family;
                    auto status = Family(request->namespace_name(), &family);
                    return status.ok() ? batch->DeleteRange(*family, Slice(request->begin()), Slice(request->end())) : status;
                });
        });
}

grpc::Status AxiomService::Write(grpc::ServerContext* context, const wire::WriteRequest* request,
                                 wire::WriteResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Write,
        [&](RequestScope& scope, bool& submitted) {
            if (!request->mutations_size()) return Invalid("write batch must contain at least one mutation");
            if (static_cast<uint64_t>(request->mutations_size()) > config_.max_batch_operations)
                return Exhausted("write batch exceeds operation limit");
            auto canonical = CanonicalStart(4, request->namespace_name(), request->policy());
            CanonicalNumber(canonical, request->mutations_size());
            for (const auto& mutation : request->mutations()) {
                switch (mutation.operation_case()) {
                case wire::Mutation::kPut:
                    canonical.push_back(1); CanonicalBytes(canonical, mutation.put().key());
                    CanonicalBytes(canonical, mutation.put().value()); break;
                case wire::Mutation::kDelete:
                    canonical.push_back(2); CanonicalBytes(canonical, mutation.delete_().key()); break;
                case wire::Mutation::kDeleteRange:
                    if (!ValidRange(mutation.delete_range().begin(), mutation.delete_range().end()))
                        return Invalid("batch range begin must sort before end");
                    canonical.push_back(3); CanonicalBytes(canonical, mutation.delete_range().begin());
                    CanonicalBytes(canonical, mutation.delete_range().end()); break;
                case wire::Mutation::OPERATION_NOT_SET:
                    return Invalid("every batch mutation must specify an operation");
                }
            }
            return RunWrite(*context, scope, request->policy(), request->retry(), canonical, response, submitted,
                [&](WriteBatch* batch) {
                    std::unique_ptr<ColumnFamilyHandle> family;
                    auto status = Family(request->namespace_name(), &family);
                    if (!status.ok()) return status;
                    for (const auto& mutation : request->mutations()) {
                        switch (mutation.operation_case()) {
                        case wire::Mutation::kPut:
                            status = batch->Put(*family, Slice(mutation.put().key()), Slice(mutation.put().value())); break;
                        case wire::Mutation::kDelete:
                            status = batch->Delete(*family, Slice(mutation.delete_().key())); break;
                        case wire::Mutation::kDeleteRange:
                            status = batch->DeleteRange(*family, Slice(mutation.delete_range().begin()), Slice(mutation.delete_range().end())); break;
                        case wire::Mutation::OPERATION_NOT_SET: return Status::InvalidArgument("missing batch operation");
                        }
                        if (!status.ok()) return status;
                    }
                    return Status::OK();
                });
        });
}

grpc::Status AxiomService::MultiGet(grpc::ServerContext* context,
                                    const wire::MultiGetRequest* request,
                                    wire::MultiGetResponse* response) {
    return Unary(context, *request, response, request->namespace_name(), Access::Read,
        [&](RequestScope& scope, bool&) {
            const size_t count = static_cast<size_t>(request->keys_size());
            if (count > config_.max_batch_operations) return Exhausted("MultiGet exceeds key count limit");
            std::unique_ptr<ColumnFamilyHandle> family;
            auto result = Family(request->namespace_name(), &family);
            if (!result.ok()) { SetOutcome(result, response->mutable_outcome()); return grpc::Status::OK; }
            std::vector<Slice> keys;
            keys.reserve(count);
            for (const auto& key : request->keys()) keys.emplace_back(key);
            std::vector<const ColumnFamilyHandle*> families(count, family.get());
            std::vector<std::vector<uint8_t>> values(count);
            std::vector<Status> statuses(count);
            auto check = scope.Check();
            if (!check.ok()) return check;
            // The native call pins one snapshot for all keys and retains each
            // key's independent status, including duplicates and missing keys.
            result = db_.MultiGet({}, families.data(), keys.data(), count, values.data(), statuses.data());
            SetOutcome(result, response->mutable_outcome());
            if (!result.ok()) return grpc::Status::OK;
            size_t payload_bytes = 0;
            for (size_t i = 0; i < count; ++i) {
                check = scope.Check();
                if (!check.ok()) return check;
                if (values[i].size() > config_.max_response_bytes - payload_bytes)
                    return Exhausted("MultiGet exceeds response byte limit");
                payload_bytes += values[i].size();
                auto* output = response->add_results();
                SetOutcome(statuses[i], output->mutable_outcome());
                if (statuses[i].ok() && !values[i].empty()) output->set_value(values[i].data(), values[i].size());
            }
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::Scan(grpc::ServerContext* context, const wire::ScanRequest* request,
                                grpc::ServerWriter<wire::ScanItem>* writer) {
    OperationTimer timer(operation_metrics_, Command::Scan);
    bool engine_failure = false;
    auto result_status = RpcBoundary(*context, false, [&]() -> grpc::Status {
    try {
        auto check = Authorize(*context, request->namespace_name(), Access::Read);
        if (!check.ok()) return check;
        RequestScope scope(*this, *context, request->ByteSizeLong());
        if (!scope.status().ok()) return scope.status();
        if (!request->limit()) return Invalid("scan requires a positive row limit");
        if (request->limit() > config_.max_scan_rows) return Exhausted("scan exceeds row limit");
        if (request->has_begin() && request->has_end() && !ValidRange(request->begin(), request->end()))
            return Invalid("scan begin must sort before end");
        uint64_t rows = 0;
        size_t response_bytes = 0;
        auto emit = [&](wire::ScanItem& item) -> grpc::Status {
            auto status = scope.Check();
            if (!status.ok()) return status;
            const size_t bytes = item.ByteSizeLong();
            if (bytes > config_.max_response_bytes - response_bytes)
                return Exhausted("scan exceeds cumulative response byte limit");
            response_bytes += bytes;
            if (!writer->Write(item)) {
                status = scope.Check();
                return status.ok() ? grpc::Status(grpc::StatusCode::CANCELLED, "scan stream closed") : status;
            }
            return scope.Check();
        };
        auto finish = [&](const Status& status, bool limited) -> grpc::Status {
            engine_failure = !status.ok();
            wire::ScanItem item;
            SetOutcome(status, item.mutable_summary()->mutable_outcome());
            item.mutable_summary()->set_rows(rows);
            item.mutable_summary()->set_limit_reached(limited);
            return emit(item);
        };
        std::unique_ptr<ColumnFamilyHandle> family;
        auto result = Family(request->namespace_name(), &family);
        if (!result.ok()) return scope.Finish(finish(result, false));
        ReadOptions options;
        if (request->has_begin()) options.iterate_lower_bound = Slice(request->begin());
        if (request->has_end()) options.iterate_upper_bound = Slice(request->end());
        check = scope.Check();
        if (!check.ok()) return check;
        auto iterator = db_.NewIterator(options, *family);
        if (!iterator) return {grpc::StatusCode::INTERNAL, "engine returned no iterator"};
        if (!iterator->status().ok()) return scope.Finish(finish(iterator->status(), false));
        if (request->reverse()) iterator->SeekToLast();
        else iterator->SeekToFirst();
        while (iterator->Valid() && rows < request->limit()) {
            check = scope.Check();
            if (!check.ok()) return check;
            const auto key = iterator->key();
            const auto value = iterator->value();
            const size_t remaining = config_.max_response_bytes - response_bytes;
            if (key.size() > remaining || value.size() > remaining - key.size())
                return Exhausted("scan record exceeds response byte limit");
            wire::ScanItem item;
            item.mutable_record()->set_key(key.data(), key.size());
            item.mutable_record()->set_value(value.data(), value.size());
            check = emit(item);
            if (!check.ok()) return check;
            ++rows;
            if (rows == request->limit()) break;
            if (request->reverse()) iterator->Prev();
            else iterator->Next();
        }
        return scope.Finish(finish(iterator->status(), rows == request->limit()));
    } catch (const std::bad_alloc&) {
        return Exhausted("server allocation failed");
    } catch (const std::exception&) {
        return {grpc::StatusCode::INTERNAL, "scan execution failed"};
    } catch (...) {
        return {grpc::StatusCode::INTERNAL, "scan execution failed"};
    }
    });
    timer.Finish(result_status.ok(), result_status.ok() && engine_failure);
    return result_status;
}

grpc::Status AxiomService::Health(grpc::ServerContext* context, const wire::HealthRequest* request,
                                  wire::HealthResponse* response) {
    return Unary(context, *request, response, {}, Access::Admin,
        [&](RequestScope&, bool&) {
            std::vector<ColumnFamilyDescriptor> families;
            auto result = db_.ListColumnFamilies(&families);
            // Read cold per-DB state; a readable catalog does not establish a
            // healthy durability path. This check never syncs or clears errors.
            if (result.ok()) {
                uint64_t wal = 0, terminal = 0, retrying = 0, closing = 0, reopen = 0;
                uint64_t background = 0, failed_jobs = 0, background_reopen = 0, read_only = 0;
                if (!db_.GetIntProperty("axiom.wal-error", &wal) ||
                    !db_.GetIntProperty("axiom.terminal-io-error", &terminal) ||
                    !db_.GetIntProperty("axiom.io-retrying-requests", &retrying) ||
                    !db_.GetIntProperty("axiom.shutdown-in-progress", &closing) ||
                    !db_.GetIntProperty("axiom.requires-reopen", &reopen) ||
                    !db_.GetIntProperty("axiom.background-error", &background) ||
                    !db_.GetIntProperty("axiom.failed-background-jobs", &failed_jobs) ||
                    !db_.GetIntProperty("axiom.background-recovery-requires-reopen", &background_reopen) ||
                    !db_.GetIntProperty("axiom.read-only-error", &read_only))
                    result = Status::ShutdownInProgress("database closed during health collection");
                else if (wal || terminal)
                    result = Status::IOError("database recorded an I/O error; reopen required");
                else if (reopen) result = Status::Corruption("routing state requires recovery");
                else if (closing) result = Status::ShutdownInProgress("database is shutting down");
                else if (background_reopen)
                    result = Status::Incomplete("background publication requires reopen");
                else if (background || read_only)
                    result = Status::IOError(failed_jobs ? "background I/O recovery is pending; new writes are stopped" :
                        "background I/O error remains latched; explicit Resume is required");
                else if (retrying) result = Status::Busy("database is retrying refused storage I/O");
            }
            if (result.ok() && stopping_.load(std::memory_order_acquire))
                result = Status::ShutdownInProgress("server is shutting down");
            if (result.ok() && sessions_ && sessions_->RequiresRecovery())
                result = Status::Incomplete("namespace command recovery requires reopen");
            SetOutcome(result, response->mutable_outcome());
            response->set_ready(result.ok());
            response->set_active_calls(active_.load(std::memory_order_relaxed));
            response->set_admitted_calls_total(admitted_.load(std::memory_order_relaxed));
            response->set_rejected_calls_total(rejected_.load(std::memory_order_relaxed));
            return grpc::Status::OK;
        });
}

grpc::Status AxiomService::Metrics(grpc::ServerContext* context, const wire::MetricsRequest* request,
                                   wire::MetricsResponse* response) {
    return Unary(context, *request, response, {}, Access::Admin,
        [&](RequestScope& scope, bool&) {
            auto check = scope.Check();
            if (!check.ok()) return check;
            std::string metrics;
            auto result = CollectMetrics(&metrics);
            if (result.ok()) {
                if (metrics.size() > config_.max_response_bytes) return Exhausted("metrics exceed response byte limit");
                response->set_prometheus_text(std::move(metrics));
            }
            SetOutcome(result, response->mutable_outcome());
            return grpc::Status::OK;
        });
}

Status AxiomService::CollectMetrics(std::string* output) const {
    if (!output) return Status::InvalidArgument("null server metrics output");
    try {
        StatisticsSnapshot snapshot;
        auto status = CollectStatistics(db_, &snapshot); if (!status.ok()) return status;
        std::string text;
        status = FormatPrometheus(snapshot, &text); if (!status.ok()) return status;
        auto metric = [&](const char* name, const char* type, const char* help, uint64_t value) {
            text += "# HELP "; text += name; text += ' '; text += help;
            text += "\n# TYPE "; text += name; text += ' '; text += type;
            text += '\n'; text += name; text += ' '; text += std::to_string(value); text += '\n';
        };
        metric("axiom_server_active_calls", "gauge", "Admitted gRPC calls currently executing.", active_.load(std::memory_order_relaxed));
        metric("axiom_server_admitted_calls_total", "counter", "gRPC calls admitted since server startup.", admitted_.load(std::memory_order_relaxed));
        metric("axiom_server_rejected_calls_total", "counter", "gRPC authentication or admission rejections since startup.", rejected_.load(std::memory_order_relaxed));
        metric("axiom_server_sessions", "gauge", "Retained sessions including expired entries awaiting cleanup.", sessions_ ? sessions_->Size() : 0);
        metric("axiom_server_namespace_recovery_required", "gauge", "An uncertain namespace command requires reopen.", sessions_ && sessions_->RequiresRecovery());
        metric("axiom_server_transactions", "gauge", "Managed native transactions currently retained.", transactions_ ? transactions_->Size() : 0);
        if (logging_) metric("axiom_server_logger_errors_total", "counter", "Failed shared server/engine diagnostic sink or formatting attempts.", logging_->failure_count());
        operation_metrics_.AppendPrometheus(&text);
        *output = std::move(text); return {};
    } catch (...) { return {Status::Code::kIncomplete}; }
}

} // namespace axiom::server
