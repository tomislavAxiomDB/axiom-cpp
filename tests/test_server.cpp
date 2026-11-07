#include "service.h"
#include "grpc_runtime.h"
#include "axiom/db.h"
#include <grpcpp/grpcpp.h>
#include <openssl/ssl.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
// Only anonymous-drain arms this probe. Shared ownership keeps the fixture
// state alive even when an unpatched library releases its runtime count before
// the intercepted TLS destructor returns.
struct RuntimeDrainProbe {
    const std::thread::id owner = std::this_thread::get_id();
    std::mutex mutex;
    std::condition_variable changed;
    bool tls_held = false;
    bool release_tls = false;
    bool tls_returned = false;
    bool application_owners_gone = false;
    bool owned_release_returned = false;
    std::atomic<bool> guard_returned{false};
    enum class Failure { None, CheckpointTimeout, ShutdownBeforeTls, GuardBeforeTls } failure = Failure::None;
};
std::shared_ptr<RuntimeDrainProbe> runtime_drain_probe;

template <class Function>
Function NextSymbol(const char* name) {
    const auto function = reinterpret_cast<Function>(dlsym(RTLD_NEXT, name));
    if (!function) std::abort();
    return function;
}
} // namespace

// Executable interposition is required: GNU --wrap cannot rewrite calls from
// the already linked gRPC shared library. These symbols exist only in this
// correctness-fixture executable, never in axiomd or the native engine.
extern "C" void SSL_CTX_free(SSL_CTX* context) {
    static const auto real_free = NextSymbol<void (*)(SSL_CTX*)>("SSL_CTX_free");
    const auto probe = std::atomic_load_explicit(&runtime_drain_probe, std::memory_order_acquire);
    bool held = false;
    if (probe && context && std::this_thread::get_id() != probe->owner) {
        std::unique_lock<std::mutex> lock(probe->mutex);
        if (!probe->tls_held) {
            held = true;
            probe->tls_held = true;
            probe->changed.notify_all();
            probe->changed.wait(lock, [&] { return probe->release_tls; });
        }
    }
    real_free(context);
    if (held) {
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->tls_returned = true;
        probe->changed.notify_all();
    }
}

extern "C" void grpc_shutdown(void) {
    static const auto real_shutdown = NextSymbol<void (*)(void)>("grpc_shutdown");
    real_shutdown();
    const auto probe = std::atomic_load_explicit(&runtime_drain_probe, std::memory_order_acquire);
    if (probe && std::this_thread::get_id() == probe->owner) {
        std::lock_guard<std::mutex> lock(probe->mutex);
        if (probe->application_owners_gone) {
            probe->owned_release_returned = true;
            probe->changed.notify_all();
        }
    }
}

namespace {
namespace wire = axiom::rpc::v1;
using Clock = std::chrono::system_clock;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
void Ok(const grpc::Status& status) {
    Require(status.ok(), "gRPC " + std::to_string(status.error_code()) + ": " + status.error_message());
}
void Ok(const wire::Outcome& outcome) {
    Require(outcome.code() == wire::RESULT_OK, "engine " + std::to_string(outcome.code()) + ": " + outcome.message());
    Require(!outcome.outcome_uncertain(), "successful response marked uncertain");
}
void Deadline(grpc::ClientContext& context) {
    context.set_deadline(Clock::now() + std::chrono::seconds(5));
}
std::string Read(const char* path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), std::string("cannot read ") + path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Small public-API correctness geometry, deliberately separate from benchmarks.
axiom::Options Fixture() {
    axiom::Options options;
    options.disable_wal = false;
    options.error_if_exists = true;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2;
    options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10;
    options.flush_threads = 2;
    options.compaction_threads = 2;
    options.k_l0 = 2;
    options.k_general = 2;
    options.routing_bits = 12;
    return options;
}

void Initialize(const std::string& path) {
    Require(!std::filesystem::exists(path), "fixture database must not already exist");
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path, &db));
    axiom::WriteOptions writes;
    writes.sync = true;
    Ok(db->Put(writes, "seed", "seed-value"));
    Ok(db->Put(writes, "oversized", std::string(80u << 10, 'x')));
    std::unique_ptr<axiom::ColumnFamilyHandle> family;
    Ok(db->CreateColumnFamily("private", {}, &family));
    Ok(db->Put(writes, *family, "secret", "private-value"));
    Ok(db->Close());
}

class Client {
public:
    explicit Client(std::shared_ptr<grpc::Channel> channel)
        : stub(wire::Axiom::NewStub(std::move(channel))) {}
    wire::GetResponse Get(const std::string& key, const std::string& family = {}) {
        grpc::ClientContext context;
        Deadline(context);
        wire::GetRequest request;
        request.set_key(key);
        request.set_namespace_name(family);
        wire::GetResponse response;
        Ok(stub->Get(&context, request, &response));
        return response;
    }
    wire::RetryToken Token() {
        if (session.empty()) {
            grpc::ClientContext context; Deadline(context);
            wire::OpenSessionRequest request; request.set_lifetime_ms(60000);
            wire::OpenSessionResponse response;
            Ok(stub->OpenSession(&context, request, &response)); Ok(response.outcome());
            Require(response.server_api_version() == 3 && !response.session_id().empty(), "missing retry protocol version/session");
            session = response.session_id();
        }
        wire::RetryToken token; token.set_session_id(session); token.set_request_number(next_request);
        return token;
    }
    template<class Request> void Prepare(Request& request) { *request.mutable_retry() = Token(); }
    void Accepted(const wire::WriteResponse& response) { Ok(response.outcome()); ++next_request; }
    void Put(const std::string& key, const std::string& value) {
        grpc::ClientContext context;
        Deadline(context);
        wire::PutRequest request;
        request.set_key(key);
        request.set_value(value);
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        wire::WriteResponse response;
        Prepare(request);
        Ok(stub->Put(&context, request, &response));
        Accepted(response);
    }
    void Value(const std::string& key, const std::string& expected) {
        auto response = Get(key);
        Ok(response.outcome());
        Require(response.value() == expected, "wrong value for key");
    }
    void Missing(const std::string& key) {
        auto response = Get(key);
        Require(response.outcome().code() == wire::RESULT_NOT_FOUND, "expected missing key");
        Require(response.value().empty(), "missing key returned a value");
    }
    std::unique_ptr<wire::Axiom::Stub> stub;
    std::string session;
    uint64_t next_request = 1;
};

struct ScanResult {
    grpc::Status transport;
    std::vector<std::string> keys;
    wire::ScanSummary summary;
    bool has_summary = false;
};
ScanResult Scan(Client& client, const wire::ScanRequest& request) {
    grpc::ClientContext context;
    Deadline(context);
    auto stream = client.stub->Scan(&context, request);
    ScanResult result;
    wire::ScanItem item;
    while (stream->Read(&item)) {
        Require(!result.has_summary, "scan emitted data after terminal summary");
        if (item.has_record()) result.keys.push_back(item.record().key());
        else if (item.has_summary()) {
            result.has_summary = true;
            result.summary = item.summary();
        } else throw std::runtime_error("scan emitted empty item");
    }
    result.transport = stream->Finish();
    return result;
}
void ScanOk(const ScanResult& result, std::vector<std::string> keys, bool limited) {
    Ok(result.transport);
    Require(result.has_summary, "scan missing terminal summary");
    Ok(result.summary.outcome());
    Require(result.keys == keys && result.summary.rows() == keys.size(), "wrong scan order/count/bounds");
    Require(result.summary.limit_reached() == limited, "wrong scan limit indicator");
}

void Exercise(Client& client) {
    client.Value("seed", "seed-value");
    const std::string binary_key("\0k\xff", 3);
    const std::string binary_value("v\0\xff", 3);
    client.Put(binary_key, binary_value);
    client.Value(binary_key, binary_value);
    client.Put("", "empty-key");
    client.Value("", "empty-key");
    client.Put("empty-value", "");
    client.Value("empty-value", "");

    for (int durability : {0, 99}) {
        grpc::ClientContext context;
        Deadline(context);
        wire::PutRequest request;
        request.set_key("invalid-durability");
        request.set_value("must-not-commit");
        request.mutable_policy()->set_durability(static_cast<wire::Durability>(durability));
        client.Prepare(request);
        wire::WriteResponse response;
        Require(client.stub->Put(&context, request, &response).error_code() == grpc::StatusCode::INVALID_ARGUMENT,
                "unspecified/unknown durability accepted");
        client.Missing("invalid-durability");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::WriteRequest request;
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        auto* put = request.add_mutations()->mutable_put();
        put->set_key("must-not-commit");
        put->set_value("partial-batch");
        auto* invalid = request.add_mutations()->mutable_delete_range();
        invalid->set_begin("z");
        invalid->set_end("a");
        client.Prepare(request);
        wire::WriteResponse response;
        Require(client.stub->Write(&context, request, &response).error_code() == grpc::StatusCode::INVALID_ARGUMENT,
                "invalid final batch mutation accepted");
        client.Missing("must-not-commit");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::WriteRequest request;
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        auto* put = request.add_mutations()->mutable_put();
        put->set_key("atomic-1"); put->set_value("initial");
        put = request.add_mutations()->mutable_put();
        put->set_key("atomic-2"); put->set_value("second");
        request.add_mutations()->mutable_delete_()->set_key("atomic-1");
        put = request.add_mutations()->mutable_put();
        put->set_key("atomic-1"); put->set_value("final");
        client.Prepare(request);
        wire::WriteResponse response;
        Ok(client.stub->Write(&context, request, &response));
        client.Accepted(response);
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::MultiGetRequest request;
        for (const char* key : {"atomic-1", "missing", "atomic-2", "atomic-1"}) request.add_keys(key);
        wire::MultiGetResponse response;
        Ok(client.stub->MultiGet(&context, request, &response));
        Ok(response.outcome());
        Require(response.results_size() == 4, "MultiGet lost result positions");
        Require(response.results(0).value() == "final" && response.results(2).value() == "second" &&
                response.results(3).value() == "final", "MultiGet order/duplicate or batch order failure");
        Ok(response.results(0).outcome()); Ok(response.results(2).outcome()); Ok(response.results(3).outcome());
        Require(response.results(1).outcome().code() == wire::RESULT_NOT_FOUND && response.results(1).value().empty(),
                "MultiGet did not preserve missing-key status");
    }
    for (int count : {0, 33}) {
        grpc::ClientContext context;
        Deadline(context);
        wire::WriteRequest request;
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        for (int i = 0; i < count; ++i) request.add_mutations()->mutable_put()->set_key("over-limit-batch");
        client.Prepare(request);
        wire::WriteResponse response;
        const auto expected = count == 0 ? grpc::StatusCode::INVALID_ARGUMENT : grpc::StatusCode::RESOURCE_EXHAUSTED;
        Require(client.stub->Write(&context, request, &response).error_code() == expected, "batch operation limit failed");
        client.Missing("over-limit-batch");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::MultiGetRequest request;
        for (int i = 0; i < 33; ++i) request.add_keys("seed");
        wire::MultiGetResponse response;
        Require(client.stub->MultiGet(&context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
                "MultiGet key limit failed");
    }
    for (const char* key : {"scan/a", "scan/b", "scan/c", "scan/d"}) client.Put(key, "value");
    wire::ScanRequest scan;
    scan.set_begin("scan/b"); scan.set_end("scan/d"); scan.set_limit(16);
    ScanOk(Scan(client, scan), {"scan/b", "scan/c"}, false);
    scan.set_reverse(true);
    ScanOk(Scan(client, scan), {"scan/c", "scan/b"}, false);
    scan.set_limit(1);
    ScanOk(Scan(client, scan), {"scan/c"}, true);
    scan.set_limit(0);
    Require(Scan(client, scan).transport.error_code() == grpc::StatusCode::INVALID_ARGUMENT, "unbounded scan accepted");
    scan.set_limit(17);
    Require(Scan(client, scan).transport.error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED, "scan row limit failed");
    scan.set_limit(16); scan.set_begin("z"); scan.set_end("a");
    Require(Scan(client, scan).transport.error_code() == grpc::StatusCode::INVALID_ARGUMENT, "invalid scan bounds accepted");
    scan.set_reverse(false); scan.set_begin(""); scan.set_end(std::string(1, '\1'));
    ScanOk(Scan(client, scan), {"", binary_key}, false);
    scan.set_begin("oversized"); scan.set_end("oversizee");
    Require(Scan(client, scan).transport.error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
            "scan response byte budget failed");
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::GetRequest request; request.set_key("oversized");
        wire::GetResponse response;
        Require(client.stub->Get(&context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
                "Get response byte budget failed");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::MultiGetRequest request; request.add_keys("oversized");
        wire::MultiGetResponse response;
        Require(client.stub->MultiGet(&context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
                "MultiGet response byte budget failed");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::PutRequest request;
        request.set_key("too-large-write"); request.set_value(std::string(20u << 10, 'x'));
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        client.Prepare(request);
        wire::WriteResponse response;
        Require(client.stub->Put(&context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
                "wire request byte budget failed");
        client.Missing("too-large-write");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::DeleteRangeRequest request;
        request.set_begin("scan/b"); request.set_end("scan/d");
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        client.Prepare(request);
        wire::WriteResponse response;
        Ok(client.stub->DeleteRange(&context, request, &response)); client.Accepted(response);
        client.Value("scan/a", "value"); client.Missing("scan/b"); client.Missing("scan/c"); client.Value("scan/d", "value");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::DeleteRequest request; request.set_key(binary_key);
        request.mutable_policy()->set_durability(wire::DURABILITY_ASYNC);
        client.Prepare(request);
        wire::WriteResponse response;
        Ok(client.stub->Delete(&context, request, &response)); client.Accepted(response);
        client.Missing(binary_key);
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::GetRequest request; request.set_namespace_name("private"); request.set_key("secret");
        wire::GetResponse response;
        Require(client.stub->Get(&context, request, &response).error_code() == grpc::StatusCode::PERMISSION_DENIED,
                "namespace authorization failed");
    }
    for (bool cancel : {false, true}) {
        grpc::ClientContext context;
        if (cancel) { Deadline(context); context.TryCancel(); }
        else context.set_deadline(Clock::now() - std::chrono::seconds(1));
        wire::PutRequest request;
        request.set_key("cancelled-before-submit"); request.set_value("must-not-commit");
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        client.Prepare(request);
        wire::WriteResponse response;
        const auto expected = cancel ? grpc::StatusCode::CANCELLED : grpc::StatusCode::DEADLINE_EXCEEDED;
        Require(client.stub->Put(&context, request, &response).error_code() == expected,
                "expired/cancelled request was accepted");
        client.Missing("cancelled-before-submit");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::HealthResponse response;
        Ok(client.stub->Health(&context, {}, &response)); Ok(response.outcome());
        Require(response.ready() && response.active_calls() >= 1 && response.admitted_calls_total() > 1 &&
                response.rejected_calls_total() >= 1, "health did not report live admission state");
    }
    {
        grpc::ClientContext context;
        Deadline(context);
        wire::MetricsResponse response;
        Ok(client.stub->Metrics(&context, {}, &response)); Ok(response.outcome());
        Require(response.prometheus_text().find("axiom_disk_gets_total") != std::string::npos &&
                response.prometheus_text().find("# TYPE") != std::string::npos, "missing engine Prometheus metrics");
    }
    client.Put("durable-marker", "sync-survives-restart");
}

void RetrySemantics(Client& client) {
    wire::PutRequest original;
    original.set_key("retry/identity"); original.set_value("first");
    original.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
    client.Prepare(original);
    grpc::ClientContext first_context; Deadline(first_context);
    wire::WriteResponse response;
    Ok(client.stub->Put(&first_context, original, &response));
    client.Accepted(response); Require(!response.replayed(), "new request reported replay");

    grpc::ClientContext open_context; Deadline(open_context);
    wire::OpenSessionRequest open; open.set_lifetime_ms(60000);
    wire::OpenSessionResponse session;
    Ok(client.stub->OpenSession(&open_context, open, &session)); Ok(session.outcome());
    wire::PutRequest newer = original;
    newer.set_value("later independent write");
    newer.mutable_retry()->set_session_id(session.session_id()); newer.mutable_retry()->set_request_number(1);
    grpc::ClientContext newer_context; Deadline(newer_context);
    Ok(client.stub->Put(&newer_context, newer, &response)); Ok(response.outcome());
    const auto before = client.Get(original.key());

    grpc::ClientContext replay_context; Deadline(replay_context);
    original.set_namespace_name("default"); // Empty/default names have one semantic identity.
    Ok(client.stub->Put(&replay_context, original, &response)); Ok(response.outcome());
    Require(response.replayed(), "latest committed request was reapplied instead of replayed");
    auto after = client.Get(original.key());
    Require(after.value() == before.value() && after.sequence() == before.sequence(), "retry overwrote a later write");
    for (unsigned variant = 0; variant < 3; ++variant) {
        auto invalid = original;
        if (variant == 0) invalid.set_value("different payload");
        if (variant == 1) invalid.mutable_retry()->set_request_number(original.retry().request_number() + 2);
        if (variant == 2) invalid.mutable_retry()->set_session_id(std::string(64, '0'));
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->Put(&context, invalid, &response));
        Require(response.outcome().code() != wire::RESULT_OK && !response.outcome().outcome_uncertain(),
                "mismatched/gapped/unknown session request was accepted");
    }
    grpc::ClientContext close_context; Deadline(close_context);
    wire::CloseSessionRequest close; close.set_session_id(session.session_id());
    wire::CloseSessionResponse closed;
    Ok(client.stub->CloseSession(&close_context, close, &closed)); Ok(closed.outcome());
    grpc::ClientContext closed_context; Deadline(closed_context);
    Ok(client.stub->Put(&closed_context, newer, &response));
    Require(response.outcome().code() != wire::RESULT_OK, "closed session was silently recreated");
    for (const char* name : {"__axiom_server_sessions_v1", "__axiom_server_future"}) {
        grpc::ClientContext context; Deadline(context);
        wire::GetRequest request; request.set_namespace_name(name); request.set_key("marker");
        wire::GetResponse hidden;
        Require(client.stub->Get(&context, request, &hidden).error_code() == grpc::StatusCode::PERMISSION_DENIED,
                "internal server namespace was exposed");
    }
    client.Value(original.key(), "later independent write");
}

void RetryWriteFile(Client& client, const char* path) {
    wire::PutRequest request;
    request.set_key("retry/restart"); request.set_value("synchronous durable receipt");
    request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
    client.Prepare(request);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    Require(request.SerializeToOstream(&file), "cannot persist request fixture"); file.close();
    grpc::ClientContext context; Deadline(context);
    wire::WriteResponse response;
    Ok(client.stub->Put(&context, request, &response)); client.Accepted(response);
    Require(!response.replayed(), "fresh durable request was a replay");
}
void RetryReadFile(Client& client, const char* path, bool foreign) {
    std::ifstream file(path, std::ios::binary);
    wire::PutRequest request; Require(request.ParseFromIstream(&file), "cannot read request fixture");
    grpc::ClientContext context; Deadline(context);
    wire::WriteResponse response;
    auto before = client.Get(request.key());
    Ok(client.stub->Put(&context, request, &response));
    if (foreign) Require(response.outcome().code() != wire::RESULT_OK, "foreign principal replayed another session");
    else { Ok(response.outcome()); Require(response.replayed(), "restart lost durable receipt"); }
    const auto after = client.Get(request.key());
    Require(after.value() == before.value() && after.sequence() == before.sequence(), "replay changed data or sequence");
}

std::vector<wire::NamespaceDescriptor> Namespaces(Client& client) {
    std::vector<wire::NamespaceDescriptor> result;
    wire::ListNamespacesRequest request; request.set_limit(1);
    for (;;) {
        grpc::ClientContext context; Deadline(context);
        wire::ListNamespacesResponse response;
        Ok(client.stub->ListNamespaces(&context, request, &response)); Ok(response.outcome());
        Require(response.namespaces_size() <= 1, "namespace listing ignored row limit");
        for (const auto& entry : response.namespaces()) {
            Require(result.empty() || entry.id() > result.back().id(), "namespace cursor repeated or reordered an identity");
            Require(entry.name().rfind("__axiom_server_", 0) != 0, "namespace listing exposed internal metadata");
            result.push_back(entry);
        }
        if (!response.has_next_after_id()) break;
        Require(response.namespaces_size() == 1 && response.next_after_id() == result.back().id(),
                "namespace page returned an invalid cursor");
        request.set_after_id(response.next_after_id());
    }
    return result;
}
uint32_t NamespaceId(Client& client, const std::string& name) {
    for (const auto& entry : Namespaces(client)) if (entry.name() == name) return entry.id();
    throw std::runtime_error("namespace not found: " + name);
}

void NamespaceSemantics(Client& client) {
    const auto before = Namespaces(client);
    Require(!before.empty() && before.front().name() == "default" && before.front().id() == 0,
            "namespace listing omitted default");
    for (const auto limit : {uint64_t{0}, UINT64_MAX}) {
        wire::ListNamespacesRequest request; request.set_limit(limit);
        wire::ListNamespacesResponse listed;
        grpc::ClientContext context; Deadline(context);
        const auto status = client.stub->ListNamespaces(&context, request, &listed);
        Require(status.error_code() == (limit ? grpc::StatusCode::RESOURCE_EXHAUSTED : grpc::StatusCode::INVALID_ARGUMENT),
                "namespace listing ignored its configured row bound");
    }
    for (const auto& name : {std::string{}, std::string("default"), std::string("invalid\0name", 12)}) {
        wire::CreateNamespaceRequest request; request.set_namespace_name(name); client.Prepare(request);
        wire::WriteResponse rejected;
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->CreateNamespace(&context, request, &rejected));
        Require(rejected.outcome().code() == wire::RESULT_INVALID_ARGUMENT && !rejected.outcome().outcome_uncertain(),
                "invalid namespace command was accepted or made uncertain");
    }
    {
        wire::DropNamespaceRequest request;
        request.set_namespace_name("__axiom_server_sessions_v1"); request.set_expected_id(1); client.Prepare(request);
        wire::WriteResponse rejected;
        grpc::ClientContext context; Deadline(context);
        Require(client.stub->DropNamespace(&context, request, &rejected).error_code() == grpc::StatusCode::PERMISSION_DENIED,
                "namespace administrator could target internal metadata");
    }
    wire::CreateNamespaceRequest create; create.set_namespace_name("rpc-admin"); client.Prepare(create);
    wire::WriteResponse response;
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->CreateNamespace(&context, create, &response)); client.Accepted(response);
        Require(!response.replayed(), "new namespace command was replayed");
    }
    const auto original = NamespaceId(client, "rpc-admin");
    {
        wire::GetRequest request; request.set_namespace_name("rpc-admin"); request.set_key("key");
        wire::GetResponse denied;
        grpc::ClientContext context; Deadline(context);
        Require(client.stub->Get(&context, request, &denied).error_code() == grpc::StatusCode::PERMISSION_DENIED,
                "namespace administration implicitly granted data access");
    }
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->CreateNamespace(&context, create, &response)); Ok(response.outcome());
        Require(response.replayed() && NamespaceId(client, "rpc-admin") == original, "namespace create retry changed identity");
    }
    wire::DropNamespaceRequest drop;
    drop.set_namespace_name("rpc-admin"); drop.set_expected_id(original); client.Prepare(drop);
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->DropNamespace(&context, drop, &response)); client.Accepted(response);
    }
    client.Prepare(create);
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->CreateNamespace(&context, create, &response)); client.Accepted(response);
    }
    const auto replacement = NamespaceId(client, "rpc-admin");
    Require(replacement > original, "namespace recreation reused an id");
    client.Prepare(drop);
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->DropNamespace(&context, drop, &response));
        Require(response.outcome().code() == wire::RESULT_ABORTED && !response.outcome().outcome_uncertain(),
                "stale namespace id was accepted or made uncertain");
    }
    Require(NamespaceId(client, "rpc-admin") == replacement, "stale drop removed replacement");
    drop.set_expected_id(replacement);
    {
        grpc::ClientContext context; Deadline(context);
        Ok(client.stub->DropNamespace(&context, drop, &response)); client.Accepted(response);
    }
    Require(Namespaces(client).size() == before.size(), "namespace cleanup left a family");
}

void NamespaceWriteFile(Client& client, const char* path) {
    wire::CreateNamespaceRequest request; request.set_namespace_name("rpc-restart"); client.Prepare(request);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    Require(request.SerializeToOstream(&file), "persist namespace request fixture"); file.close();
    grpc::ClientContext context; Deadline(context);
    wire::WriteResponse response;
    Ok(client.stub->CreateNamespace(&context, request, &response)); client.Accepted(response);
    Require(!response.replayed(), "new persistent namespace command was replayed");
}
void NamespaceReadFile(Client& client, const char* path, bool foreign) {
    std::ifstream file(path, std::ios::binary);
    wire::CreateNamespaceRequest request; Require(request.ParseFromIstream(&file), "read namespace request fixture");
    const auto before = foreign ? 0 : NamespaceId(client, request.namespace_name());
    grpc::ClientContext context; Deadline(context);
    wire::WriteResponse response;
    const auto status = client.stub->CreateNamespace(&context, request, &response);
    if (foreign) Require(status.error_code() == grpc::StatusCode::PERMISSION_DENIED, "non-admin replayed namespace command");
    else {
        Ok(status); Ok(response.outcome());
        Require(response.replayed() && NamespaceId(client, request.namespace_name()) == before,
                "restart reapplied namespace creation");
    }
}

void NamespaceDenied(Client& client) {
    grpc::ClientContext list_context; Deadline(list_context);
    wire::ListNamespacesRequest list; list.set_limit(1);
    wire::ListNamespacesResponse listed;
    Require(client.stub->ListNamespaces(&list_context, list, &listed).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "principal without namespace_admin listed namespaces");
    grpc::ClientContext create_context; Deadline(create_context);
    wire::CreateNamespaceRequest create; create.set_namespace_name("denied-namespace"); client.Prepare(create);
    wire::WriteResponse response;
    Require(client.stub->CreateNamespace(&create_context, create, &response).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "principal without namespace_admin created a namespace");
    grpc::ClientContext drop_context; Deadline(drop_context);
    wire::DropNamespaceRequest drop; drop.set_namespace_name("private"); drop.set_expected_id(1); client.Prepare(drop);
    Require(client.stub->DropNamespace(&drop_context, drop, &response).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "principal without namespace_admin dropped a namespace");
}
void Observer(Client& client) {
    grpc::ClientContext health_context; Deadline(health_context);
    wire::HealthResponse health;
    Ok(client.stub->Health(&health_context, {}, &health)); Ok(health.outcome());
    grpc::ClientContext metrics_context; Deadline(metrics_context);
    wire::MetricsResponse metrics;
    Ok(client.stub->Metrics(&metrics_context, {}, &metrics)); Ok(metrics.outcome());
    NamespaceDenied(client);
}

void Readonly(Client& client) {
    client.Value("seed", "seed-value");
    grpc::ClientContext write_context;
    Deadline(write_context);
    wire::PutRequest put;
    put.set_key("readonly-write"); put.set_value("must-not-commit");
    put.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
    wire::WriteResponse write_response;
    Require(client.stub->Put(&write_context, put, &write_response).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "read-only principal wrote data");
    client.Missing("readonly-write");
    grpc::ClientContext health_context;
    Deadline(health_context);
    wire::HealthResponse health;
    Require(client.stub->Health(&health_context, {}, &health).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "non-admin read server health");
    grpc::ClientContext metrics_context;
    Deadline(metrics_context);
    wire::MetricsResponse metrics;
    Require(client.stub->Metrics(&metrics_context, {}, &metrics).error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "non-admin read server metrics");
    NamespaceDenied(client);
}

void Denied(Client& client, bool anonymous) {
    grpc::ClientContext context;
    Deadline(context);
    wire::GetRequest request; request.set_key("seed");
    wire::GetResponse response;
    auto status = client.stub->Get(&context, request, &response);
    Require(anonymous ? !status.ok() : status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
            "unrecognized or missing client identity was accepted");
}

void AnonymousDrain(const char* address, const char* ca) {
    const auto probe = std::make_shared<RuntimeDrainProbe>();
    std::atomic_store_explicit(&runtime_drain_probe, probe, std::memory_order_release);
    std::thread observer([probe] {
        std::unique_lock<std::mutex> lock(probe->mutex);
        // A timeout fails the fixture; elapsed time is never evidence of drain.
        // The release checkpoint comes from the real matched grpc_shutdown,
        // after application owners are destroyed, not from a scheduling guess.
        if (!probe->changed.wait_for(lock, std::chrono::seconds(10), [&] {
                return probe->tls_held && probe->owned_release_returned;
            })) {
            probe->failure = RuntimeDrainProbe::Failure::CheckpointTimeout;
        } else {
            // Never hold the probe mutex while acquiring gRPC's init mutex:
            // internal cleanup can itself destroy another TLS context.
            lock.unlock();
            const bool initialized = grpc_is_initialized() != 0;
            lock.lock();
            if (!initialized)
                probe->failure = RuntimeDrainProbe::Failure::ShutdownBeforeTls;
            else if (probe->guard_returned.load(std::memory_order_acquire))
                probe->failure = RuntimeDrainProbe::Failure::GuardBeforeTls;
        }
        probe->release_tls = true;
        probe->changed.notify_all();
    });
    std::exception_ptr failure;
    try {
        axiom::server::GrpcProcessRuntime runtime;
        {
            grpc::SslCredentialsOptions tls;
            tls.pem_root_certs = Read(ca);
            Client client(grpc::CreateChannel(address, grpc::SslCredentials(tls)));
            Denied(client, true);
        }
        {
            std::lock_guard<std::mutex> lock(probe->mutex);
            probe->application_owners_gone = true;
            probe->changed.notify_all();
        }
    } catch (...) {
        failure = std::current_exception();
    }
    probe->guard_returned.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(probe->mutex);
        if (probe->tls_held && !probe->tls_returned &&
            probe->failure == RuntimeDrainProbe::Failure::None)
            probe->failure = RuntimeDrainProbe::Failure::GuardBeforeTls;
        probe->changed.notify_all();
    }
    observer.join();
    {
        std::unique_lock<std::mutex> lock(probe->mutex);
        // Retain the fixture and process even for the causal negative, until
        // the held OpenSSL call itself has returned. The outer test timeout
        // bounds a broken dependency without racing process-wide TLS cleanup.
        probe->changed.wait(lock, [&] { return !probe->tls_held || probe->tls_returned; });
    }
    std::atomic_store_explicit(&runtime_drain_probe, std::shared_ptr<RuntimeDrainProbe>{},
                               std::memory_order_release);
    if (failure) std::rethrow_exception(failure);
    Require(probe->failure != RuntimeDrainProbe::Failure::CheckpointTimeout,
            "held TLS destructor/runtime-release checkpoint was not reached");
    Require(probe->failure != RuntimeDrainProbe::Failure::ShutdownBeforeTls,
            "gRPC reported shutdown while worker SSL_CTX_free was held");
    Require(probe->failure != RuntimeDrainProbe::Failure::GuardBeforeTls,
            "process runtime guard returned before worker SSL_CTX_free completed");
}

// Deterministic admission/deadline test: a native pessimistic transaction owns
// the key, so an admitted remote write remains in the lock wait until bounded
// by its request. No scheduling sleeps or engine test hooks are needed.
wire::TransactionRef Begin(Client& client, const std::string& name = {}) {
    wire::BeginTransactionRequest request;
    request.set_namespace_name(name); request.set_session_id(client.Token().session_id());
    request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
    request.set_mode(wire::TRANSACTION_OPTIMISTIC); request.set_lock_wait_ms(0);
    wire::BeginTransactionResponse response; grpc::ClientContext context; Deadline(context);
    Ok(client.stub->BeginTransaction(&context, request, &response)); Ok(response.outcome());
    Require(!response.transaction_id().empty(), "transaction identity missing");
    wire::TransactionRef ref; ref.set_namespace_name(name); ref.set_session_id(request.session_id());
    ref.set_transaction_id(response.transaction_id()); return ref;
}
wire::TransactionWriteResponse Stage(Client& client, const wire::TransactionRef& ref, uint64_t number,
                                     wire::TransactionMutationKind kind, const std::string& key, const std::string& value) {
    wire::TransactionWriteRequest request; *request.mutable_transaction() = ref;
    request.set_operation_number(number); request.set_kind(kind); request.set_key(key); request.set_value(value);
    wire::TransactionWriteResponse response; grpc::ClientContext context; Deadline(context);
    Ok(client.stub->TransactionWrite(&context, request, &response)); return response;
}
wire::CommitTransactionRequest CommitRequest(Client& client, const wire::TransactionRef& ref) {
    wire::CommitTransactionRequest request; *request.mutable_transaction() = ref;
    request.set_request_number(client.next_request);
    request.mutable_policy()->set_durability(wire::DURABILITY_SYNC); return request;
}
wire::WriteResponse Commit(Client& client, const wire::CommitTransactionRequest& request) {
    wire::WriteResponse response; grpc::ClientContext context; Deadline(context);
    Ok(client.stub->CommitTransaction(&context, request, &response)); return response;
}
void TransactionSemantics(Client& client) {
    auto ref = Begin(client);
    auto stage = Stage(client, ref, 1, wire::TRANSACTION_PUT, "txn/private", "pending");
    Ok(stage.outcome()); Require(stage.operation_recorded() && !stage.replayed(), "fresh stage not recorded");
    stage = Stage(client, ref, 1, wire::TRANSACTION_PUT, "txn/private", "pending");
    Ok(stage.outcome()); Require(stage.operation_recorded() && stage.replayed(), "duplicate stage executed twice");
    stage = Stage(client, ref, 1, wire::TRANSACTION_PUT, "txn/private", "changed");
    Require(stage.outcome().code() != wire::RESULT_OK && !stage.operation_recorded(), "changed stage token accepted");
    stage = Stage(client, ref, 2, wire::TRANSACTION_INSERT, "txn/private", "second");
    Require(stage.outcome().code() != wire::RESULT_OK && stage.operation_recorded(), "native failed staging did not record outcome");
    auto replay_error = Stage(client, ref, 2, wire::TRANSACTION_INSERT, "txn/private", "second");
    Require(replay_error.replayed() && replay_error.operation_recorded() &&
            replay_error.outcome().code() == stage.outcome().code(), "staging error did not replay");
    client.Missing("txn/private");
    {
        wire::TransactionGetRequest request; *request.mutable_transaction() = ref; request.set_key("txn/private");
        wire::TransactionGetResponse response; grpc::ClientContext context; Deadline(context);
        Ok(client.stub->TransactionGet(&context, request, &response)); Ok(response.outcome());
        Require(response.value() == "pending", "transaction lost private value");
    }
    {
        wire::TransactionScanRequest request; *request.mutable_transaction() = ref;
        request.set_begin("txn/"); request.set_end("txn0"); request.set_limit(10); request.set_reverse(true);
        grpc::ClientContext context; Deadline(context); auto stream = client.stub->TransactionScan(&context, request);
        wire::ScanItem item; size_t records = 0, summaries = 0;
        while (stream->Read(&item)) {
            if (item.has_record()) {
                ++records; Require(item.record().key() == "txn/private" && item.record().value() == "pending", "wrong transaction scan value");
            } else { ++summaries; Ok(item.summary().outcome()); Require(item.summary().rows() == 1, "wrong transaction scan count"); }
        }
        Ok(stream->Finish()); Require(records == 1 && summaries == 1, "transaction scan missing terminal summary");
    }
    auto commit = CommitRequest(client, ref);
    auto committed = Commit(client, commit); client.Accepted(committed);
    Require(!committed.replayed(), "fresh transaction commit marked replayed");
    committed = Commit(client, commit); Ok(committed.outcome()); Require(committed.replayed(), "commit retry not resolved");
    client.Value("txn/private", "pending");
    stage = Stage(client, ref, 3, wire::TRANSACTION_PUT, "txn/private", "after-end");
    Require(stage.outcome().code() != wire::RESULT_OK, "ended transaction accepted mutation");
    ref = Begin(client);
    stage = Stage(client, ref, 1, wire::TRANSACTION_DELETE, "txn/private", ""); Ok(stage.outcome());
    wire::AbortTransactionRequest abort; *abort.mutable_transaction() = ref;
    wire::AbortTransactionResponse aborted; grpc::ClientContext abort_context; Deadline(abort_context);
    Ok(client.stub->AbortTransaction(&abort_context, abort, &aborted)); Ok(aborted.outcome());
    client.Value("txn/private", "pending");
}
void TransactionWriteFile(Client& client, const std::string& file) {
    const auto ref = Begin(client);
    Ok(Stage(client, ref, 1, wire::TRANSACTION_PUT, "txn/restart", "durable transaction receipt").outcome());
    auto request = CommitRequest(client, ref);
    std::ofstream output(file, std::ios::binary); Require(request.SerializeToOstream(&output), "cannot persist commit retry fixture");
    output.close(); Require(bool(output), "commit fixture close failed");
    auto response = Commit(client, request); Ok(response.outcome()); Require(!response.replayed(), "fresh restart commit replayed");
}
void TransactionReadFile(Client& client, const std::string& file, bool foreign) {
    wire::CommitTransactionRequest request; std::ifstream input(file, std::ios::binary);
    Require(request.ParseFromIstream(&input), "cannot read persisted commit retry fixture");
    const auto before = client.Get("txn/restart"); Ok(before.outcome());
    auto response = Commit(client, request);
    if (foreign) Require(response.outcome().code() != wire::RESULT_OK, "foreign principal resolved transaction receipt");
    else { Ok(response.outcome()); Require(response.replayed(), "restarted commit did not replay"); }
    const auto after = client.Get("txn/restart"); Ok(after.outcome());
    Require(before.value() == after.value() && before.sequence() == after.sequence(), "retry reapplied transaction commit");
}

void InProcess(const std::string& path) {
    Require(!std::filesystem::exists(path), "in-process fixture database already exists");
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path, &db));
    axiom::server::ServiceConfig config;
    config.max_active_calls = 1;
    config.max_request_bytes = 16384;
    config.max_response_bytes = 1u << 20;
    config.max_batch_operations = 32;
    config.max_scan_rows = 16;
    config.max_rpc_duration_ms = 1000;
    config.max_lock_wait_ms = 1000;
    axiom::server::SessionConfig session_config;
    session_config.max_sessions = 16; session_config.max_sessions_per_principal = 16;
    session_config.max_lifetime_ms = 60000; session_config.max_request_bytes = 65536;
    std::unique_ptr<axiom::server::SessionStore> sessions;
    Ok(axiom::server::SessionStore::Open(*db, path, session_config, &sessions));
    axiom::server::AxiomService service(*db, config,
        [](const grpc::ServerContext&, std::string_view, axiom::server::Access) { return grpc::Status::OK; },
        sessions.get(), [](const grpc::ServerContext&, std::string* principal) {
            *principal = "inprocess-fixture"; return grpc::Status::OK;
        });
    grpc::ServerBuilder builder;
    builder.AddChannelArgument(GRPC_ARG_HTTP2_BDP_PROBE, 0);
    int port = 0;
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();
    Require(server && port != 0, "could not start isolated local test server");
    grpc::ChannelArguments arguments;
    arguments.SetInt(GRPC_ARG_HTTP2_BDP_PROBE, 0);
    arguments.SetInt(GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES, 0);
    Client client(grpc::CreateCustomChannel("127.0.0.1:" + std::to_string(port),
                  grpc::InsecureChannelCredentials(), arguments));
    axiom::TransactionOptions tx_options;
    tx_options.mode = axiom::TransactionOptions::Mode::kPessimistic;
    std::unique_ptr<axiom::Transaction> transaction;
    Ok(db->BeginTransaction({}, tx_options, &transaction));
    Ok(transaction->TrackForUpdate(db->DefaultColumnFamily(), "locked"));
    const auto started = std::chrono::steady_clock::now();
    auto blocked = std::async(std::launch::async, [&] {
        grpc::ClientContext context;
        Deadline(context);
        wire::PutRequest request;
        request.set_key("locked"); request.set_value("must-not-commit");
        request.mutable_policy()->set_durability(wire::DURABILITY_SYNC);
        wire::WriteResponse response;
        client.Prepare(request);
        auto status = client.stub->Put(&context, request, &response);
        Require(status.error_code() == grpc::StatusCode::CANCELLED ||
                status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED ||
                (status.ok() && response.outcome().code() == wire::RESULT_TIMED_OUT),
                "lock-blocked write returned an unexpected status");
    });
    const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    uint64_t waiters = 0;
    do {
        Require(db->GetIntProperty("axiom.transaction-lock-waiters", &waiters), "lock wait metric unavailable");
        if (waiters) break;
        Require(std::chrono::steady_clock::now() < wait_deadline, "remote write never entered lock wait");
        std::this_thread::yield();
    } while (true);
    grpc::ClientContext context;
    Deadline(context);
    wire::GetRequest request; request.set_key("another-key");
    wire::GetResponse response;
    Require(client.stub->Get(&context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
            "concurrent request bypassed admission limit");
    blocked.get();
    Require(std::chrono::steady_clock::now() - started < std::chrono::seconds(3),
            "server duration cap did not bound the lock wait");
    Ok(transaction->Rollback());
    client.Missing("locked");

    const std::string payload(32u << 10, 'v');
    for (unsigned i = 0; i < 16; ++i)
        Ok(db->Put({}, "stream/" + std::to_string(100 + i), payload));
    grpc::ClientContext stalled_context;
    Deadline(stalled_context);
    wire::ScanRequest stalled_request;
    stalled_request.set_begin("stream/"); stalled_request.set_end("stream0"); stalled_request.set_limit(16);
    const auto stream_started = std::chrono::steady_clock::now();
    auto stalled = client.stub->Scan(&stalled_context, stalled_request);
    stalled->WaitForInitialMetadata();
    // Do not Read: the fixed HTTP/2 window cannot admit the 512KiB response.
    // Only the server's transport alarm can release this blocked stream before
    // our independent five-second client deadline.
    grpc::ClientContext saturated_context;
    Deadline(saturated_context);
    Require(client.stub->Get(&saturated_context, request, &response).error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED,
            "stalled stream did not retain its admission slot");
    // Keep withholding Read while observing server-side cleanup through its
    // admission slot. ClientReader::Finish alone does not drain buffered
    // messages, so it cannot establish when the server stopped writing.
    const auto release_deadline = stream_started + std::chrono::seconds(3);
    for (;;) {
        grpc::ClientContext released_context;
        Deadline(released_context);
        auto status = client.stub->Get(&released_context, request, &response);
        if (status.ok()) { Require(response.outcome().code() == wire::RESULT_NOT_FOUND, "unexpected key"); break; }
        Require(status.error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED &&
                std::chrono::steady_clock::now() < release_deadline, "stalled scan leaked admission capacity");
        std::this_thread::yield();
    }
    Require(std::chrono::steady_clock::now() < release_deadline,
            "stalled stream retained its slot beyond the server duration cap");
    // Once the handler has released its slot, consume any already-buffered
    // records before checking transport status, as the synchronous API expects.
    wire::ScanItem buffered;
    while (stalled->Read(&buffered)) {}
    const auto stalled_status = stalled->Finish();
    Require(stalled_status.error_code() == grpc::StatusCode::CANCELLED ||
            stalled_status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED,
            "server did not cancel an unread backpressured stream");
    Require(std::chrono::steady_clock::now() - stream_started < std::chrono::seconds(3),
            "stalled stream reached client timeout instead of server duration cap");
    service.BeginShutdown();
    db->BeginShutdown();
    grpc::ClientContext stopping_context;
    Deadline(stopping_context);
    wire::HealthResponse health;
    Ok(client.stub->Health(&stopping_context, {}, &health));
    Require(!health.ready() && health.outcome().code() == wire::RESULT_SHUTDOWN_IN_PROGRESS,
            "shutdown health remained ready");
    server->Shutdown(); server->Wait();
    Ok(db->Close());
}
} // namespace

int main(int argc, char** argv) {
    try {
        Require(argc >= 2, "expected mode");
        const std::string mode = argv[1];
        if (mode == "anonymous-drain") {
            Require(argc == 4, "anonymous-drain <address> <ca>");
            AnonymousDrain(argv[2], argv[3]);
            std::cout << "server fixture anonymous-drain passed\n";
            return 0;
        }
        // Outlive every fixture RPC owner on success and exception paths;
        // wait for gRPC's reported cleanup before process-wide TLS teardown.
        axiom::server::GrpcProcessRuntime runtime;
        if (mode == "initialize" || mode == "inprocess") {
            Require(argc == 3, "initialize/inprocess <database-directory>");
            if (mode == "initialize") Initialize(argv[2]); else InProcess(argv[2]);
        } else {
            const bool anonymous = mode == "anonymous";
            const bool file_mode = mode == "retrywrite" || mode == "retryread" || mode == "foreignretry" || mode == "txnwrite" || mode == "txnread" || mode == "foreigntxn" ||
                                   mode == "namespacewrite" || mode == "namespaceread" || mode == "foreignnamespace";
            Require(argc == (anonymous ? 4 : file_mode ? 7 : 6), "mode <address> <ca> [<client-certificate> <client-key>] [request-file]");
            grpc::SslCredentialsOptions tls;
            tls.pem_root_certs = Read(argv[3]);
            if (!anonymous) { tls.pem_cert_chain = Read(argv[4]); tls.pem_private_key = Read(argv[5]); }
            Client client(grpc::CreateChannel(argv[2], grpc::SslCredentials(tls)));
            if (mode == "exercise") { Exercise(client); RetrySemantics(client); TransactionSemantics(client); NamespaceSemantics(client); }
            else if (mode == "retrywrite") RetryWriteFile(client, argv[6]);
            else if (mode == "retryread" || mode == "foreignretry") RetryReadFile(client, argv[6], mode == "foreignretry");
            else if (mode == "txnwrite") TransactionWriteFile(client, argv[6]);
            else if (mode == "txnread" || mode == "foreigntxn") TransactionReadFile(client, argv[6], mode == "foreigntxn");
            else if (mode == "namespacewrite") NamespaceWriteFile(client, argv[6]);
            else if (mode == "namespaceread" || mode == "foreignnamespace") NamespaceReadFile(client, argv[6], mode == "foreignnamespace");
            else if (mode == "readonly") Readonly(client);
            else if (mode == "observer") Observer(client);
            else if (mode == "denied" || anonymous) Denied(client, anonymous);
            else if (mode == "verify") {
                client.Value("durable-marker", "sync-survives-restart");
                client.Value("atomic-1", "final"); client.Value("atomic-2", "second");
                client.Missing("must-not-commit"); client.Missing("readonly-write");
            } else if (mode == "crashwrite") client.Put("crash-durable", "after-ack-before-kill");
            else if (mode == "verifycrash") {
                client.Value("crash-durable", "after-ack-before-kill");
                client.Value("durable-marker", "sync-survives-restart");
            } else throw std::runtime_error("unknown mode: " + mode);
        }
        std::cout << "server fixture " << mode << " passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "server fixture failed: " << error.what() << '\n';
        return 1;
    }
}
