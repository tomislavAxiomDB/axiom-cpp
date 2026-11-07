#pragma once

#include "sessions.h"
#include "axiom/transaction.h"

#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace axiom::server {

struct TransactionConfig {
    size_t max_transactions = 0;
    size_t max_transactions_per_principal = 0;
    size_t max_transactions_per_session = 0;
    size_t max_bytes = 0;
    uint64_t max_operations = 0;
    uint64_t max_idle_ms = 0;
    uint64_t max_lifetime_ms = 0;
    int64_t max_lock_wait_ms = 0;
};
struct TransactionInfo { std::string id; };
enum class TransactionMutation { Put, Delete, Insert, Merge };
struct TransactionWriteResult {
    bool replayed = false;
    bool recorded = false; // This operation number was consumed, even on error.
};
struct TransactionScanOptions {
    std::optional<std::string_view> begin, end;
    bool reverse = false;
    uint64_t limit = 0;
    size_t max_response_bytes = 0;
};
struct TransactionScanResult {
    uint64_t rows = 0;
    bool limit_reached = false;
};

// Ephemeral, single-namespace transactions. DB and SessionStore must outlive
// the manager and all its calls. The service authenticates and authorizes the
// supplied namespace on every call; the manager also checks exact ownership.
// One operation owns a transaction at a time; competing calls return Busy.
//
// max_bytes bounds cumulative principal/session/namespace and operation input
// bytes. max_operations additionally bounds retained conflict/lock metadata;
// these are logical budgets, not a promise about native allocation sizes.
// Native reads/merge operators can allocate an existing/resolved value before
// the response budget is checked. No native iterator escapes a Scan call.
// Native lock waits use the bounded timeout chosen at Begin. Later RPC
// cancellation and expiry are observed at operation/scan-row boundaries;
// they cannot interrupt a native call already in progress.
//
// Write operation numbers start at 1. Only the latest operation may replay,
// with the same mutation and bytes; replay does not charge budgets again.
// Transactions and these staging receipts vanish on restart. Commit appends a
// durable session receipt atomically with the private writes. Every attempted
// native commit ends the transaction, even on conflict/error. Retry Commit
// with the same session request number to resolve a published receipt.
class TransactionManager {
public:
    using Clock = std::function<uint64_t()>; // Monotonic milliseconds.
    using RowConsumer = std::function<Status(Slice key, Slice value)>;
    static Status Open(DB&, SessionStore&, TransactionConfig,
                       std::unique_ptr<TransactionManager>*, Clock = {});
    ~TransactionManager();
    TransactionManager(const TransactionManager&) = delete;
    TransactionManager& operator=(const TransactionManager&) = delete;

    Status Begin(std::string_view principal, std::string_view session,
                 std::string_view namespace_name, const WriteOptions&,
                 const TransactionOptions&, TransactionInfo*);
    Status Get(std::string_view principal, std::string_view session,
               std::string_view id, std::string_view namespace_name,
               Slice key, bool for_update, std::vector<uint8_t>* value);
    Status Write(std::string_view principal, std::string_view session,
                 std::string_view id, std::string_view namespace_name,
                 uint64_t operation_number, TransactionMutation,
                 Slice key, Slice value, TransactionWriteResult*);
    Status Scan(std::string_view principal, std::string_view session,
                std::string_view id, std::string_view namespace_name,
                const TransactionScanOptions&, const RowConsumer&,
                TransactionScanResult*);
    Status Commit(std::string_view principal, std::string_view session,
                  std::string_view id, std::string_view namespace_name,
                  uint64_t request_number, const WriteOptions&, SessionResult*);
    Status Abort(std::string_view principal, std::string_view session,
                 std::string_view id, std::string_view namespace_name);

    // Stop admission and release idle transactions immediately. An operation
    // already in native code finishes at its next boundary; Stop never waits
    // for its per-transaction mutex. Stop synchronizes with an in-progress
    // expiry sweep so idle native state is released before it returns.
    // Destruction joins only the expiry thread.
    void Stop() noexcept;
    void SweepExpired() noexcept;
    size_t Size() const;
private:
    struct Impl;
    explicit TransactionManager(std::shared_ptr<Impl>);
    std::shared_ptr<Impl> impl_;
};
} // namespace axiom::server
