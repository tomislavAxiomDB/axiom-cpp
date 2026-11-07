#pragma once

#include "axiom/db.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace axiom::server {

struct SessionConfig {
    size_t max_sessions = 0;
    size_t max_sessions_per_principal = 0;
    size_t max_request_bytes = 0;
    uint64_t max_lifetime_ms = 0;
};

struct SessionInfo {
    std::string id;
    uint64_t created_unix_ms = 0;
    uint64_t expires_unix_ms = 0;
    uint64_t last_request_number = 0;
};
struct SessionResult {
    bool replayed = false;
    bool outcome_uncertain = false;
};

enum class NamespaceOperation : uint8_t { Create = 1, Drop = 2 };

// A database has exactly one store, owned by its exclusive server process.
// DB and the store must outlive every call. Stop rejects admission; it does
// not join callers, close DB, or make destruction concurrent with use safe.
//
// Only registered sessions execute. One receipt is retained per live session:
// request numbers start at 1 and increase by one, the latest can replay, and
// older/gapped numbers are rejected. Expired/closed/unknown sessions are never
// recreated implicitly. Clients must serialize different requests per session.
// A session belongs to one exact authenticated principal; authorization for
// the current namespace must additionally be checked by the caller on retries.
//
// Sidecar SERVER_IDENTITY is database metadata and must be included in every
// checkpoint/backup with IDENTITY. Open binds it to that database identity,
// durably records bootstrap intent before creating the internal family, and
// refuses to adopt an existing unrelated family. This implementation uses
// Directory storage. It requires WAL and never changes engine Options.
class SessionStore {
public:
    inline static constexpr const char* kSessionCF = "__axiom_server_sessions_v1";
    inline static constexpr const char* kIdentityFile = "SERVER_IDENTITY";
    using Clock = std::function<uint64_t()>;
    using MutationBuilder = std::function<Status(WriteBatch*)>;
    using CommitBuilder = std::function<Status(const ColumnFamilyHandle&, Slice receipt_key, Slice receipt_value)>;

    static bool IsInternalNamespace(std::string_view name) noexcept;
    static Status Open(DB& database, const std::string& database_directory,
                       SessionConfig config, std::unique_ptr<SessionStore>* output,
                       Clock clock = {});
    ~SessionStore();
    SessionStore(const SessionStore&) = delete;
    SessionStore& operator=(const SessionStore&) = delete;

    Status Create(std::string_view principal, uint64_t lifetime_ms, SessionInfo* output);
    Status Close(std::string_view principal, std::string_view id);
    Status Validate(std::string_view principal, std::string_view id, SessionInfo* output);
    // canonical_request is an unambiguous versioned encoding of method,
    // normalized namespace, logical operations and policy. The store hashes
    // those bytes plus sync, never native family IDs. A replay never calls
    // build, so it remains recognizable after a family has been dropped.
    // build must have no DB side effects: it only appends private mutations.
    // The store appends its receipt to that same atomic cross-family batch.
    // A concurrent call on this session returns Busy without waiting.
    Status Execute(std::string_view principal, std::string_view id,
                   uint64_t request_number, std::string_view canonical_request,
                   const WriteOptions& options, const MutationBuilder& build,
                   SessionResult* output);
    // Internal server integration for native transactions. A new request calls
    // commit with a borrowed private-family receipt. It must append that receipt
    // to the SAME native transaction as the user's mutations and return Commit's
    // status. A replay does not invoke commit. Do not expose this callback to
    // untrusted users or publish its receipt independently of the user writes.
    Status ExecuteTransaction(std::string_view principal, std::string_view id,
                              uint64_t request_number, std::string_view canonical_request,
                              const WriteOptions& options, const CommitBuilder& commit,
                              SessionResult* output);
    // Synchronous administrative command with the same session numbering and
    // replay rules as data writes. Creation requires expected_drop_id == 0;
    // drop requires the exact nonzero id returned by namespace listing and a
    // zero TTL. A bounded durable intent bridges catalog and WAL publication.
    // Startup completes an intent before admitting requests or expiring its
    // session. An unresolved command requires reopen and cannot be closed or
    // pruned out of the session store. Other sessions can continue data work.
    Status ExecuteNamespace(std::string_view principal, std::string_view id,
                            uint64_t request_number, NamespaceOperation operation,
                            std::string_view name, uint32_t expected_drop_id,
                            uint64_t ttl_seconds, SessionResult* output);
    void Stop() noexcept;
    size_t Size() const;
    bool RequiresRecovery() const noexcept;

private:
    friend struct SessionStoreTestPeer;
    using TestHook = std::function<void(std::string_view)>;
    struct Impl;
    explicit SessionStore(std::unique_ptr<Impl> implementation);
    static Status OpenImpl(DB&, const std::string&, SessionConfig,
                           std::unique_ptr<SessionStore>*, Clock, TestHook);
    std::unique_ptr<Impl> impl_;
};

} // namespace axiom::server
