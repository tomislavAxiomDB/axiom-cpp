#pragma once

#include "diagnostic.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sys/types.h>

namespace axiom {
class OptionalCompactionIo;
class IoRetryContext;

// Database-wide asynchronous input-read service for cooperative compaction.
// The service owns one io_uring completion thread, regardless of merge fan-in
// or the number of concurrent logical compactions. Its request capacity is the
// structural maximum number of open input cursors across the bounded range
// workers. IoScheduler independently learns how many of those requests the
// device should issue concurrently. A cursor may own only one token, so request
// and buffer memory remain bounded by open cursors.
class CompactionReadPipeline {
public:
    using Token = uint64_t;

    struct Stats {
        size_t capacity = 0;
        size_t active = 0;
        size_t kernel_inflight = 0;
        size_t peak_kernel_inflight = 0;
        uint64_t submitted = 0;
        uint64_t completed = 0;
        // A transport refusal disables new async admission. Existing tokens
        // still retain their buffers/credits until their completion is drained.
        int transport_error = 0;
        // EOVERFLOW refuses new asynchronous requests after token exhaustion;
        // EILSEQ records a separately reported token-collision invariant.
        // Already accepted requests continue through their own completions.
        int admission_error = 0;
        // An unowned/duplicate physical completion stops admission and makes
        // affected requests fail only after their genuine SQEs have drained.
        int completion_error = 0;
        uint64_t invalid_completions = 0;
        size_t admission_waiters = 0;
        size_t completion_waiters = 0;
        // Diagnostic witness published after the final pending-queue check.
        bool waiting_for_events = false;
    };

    explicit CompactionReadPipeline(size_t max_inflight, DiagnosticContext diagnostics = {});
    ~CompactionReadPipeline();
    CompactionReadPipeline(const CompactionReadPipeline&) = delete;
    CompactionReadPipeline& operator=(const CompactionReadPipeline&) = delete;

    bool available() const noexcept;
    // Zero means no request was accepted; the caller retains its buffer and
    // may read synchronously. An exception also accepts no caller buffer.
    // Tokens are never reused during this service's
    // lifetime. invocation_owner is explicit, borrowed only during Submit,
    // and used for an impossible token collision's invariant policy. A null
    // owner stays ownerless even when the caller has an ambient retry scope.
    Token Submit(int fd, void* buffer, size_t bytes, off_t offset,
                 OptionalCompactionIo* optional_io = nullptr,
                 IoRetryContext* invocation_owner = nullptr,
                 size_t max_transfer_bytes = 0);
    // Explicit asynchronous owner binding. Unlike Submit's collision-only
    // argument, completion_owner must outlive Wait(token), or the pipeline
    // destructor when the token is not waited. It is used only to publish a
    // physical-completion invariant before sibling work joins. Null remains
    // ownerless; this service never adopts an ambient retry context.
    Token SubmitOwned(int fd, void* buffer, size_t bytes, off_t offset,
                      IoRetryContext* completion_owner,
                      OptionalCompactionIo* optional_io = nullptr,
                      size_t max_transfer_bytes = 0);
    // Remains valid after available() becomes false: a previously accepted
    // token must never release its caller buffer before its own completion.
    // Extra stale/foreign CQEs do not count as completions. This is not a
    // quiescence proof for a lost genuine CQE or a forged currently-live ID:
    // no cancellation/queue teardown substitutes for the genuine drain.
    ssize_t Wait(Token token);
    Stats GetStats() const;

private:
    friend class CompactionReadPipelineTestPeer;
    void SetNextTokenForTesting(Token token);
    void SetNextOperationForTesting(size_t slot, uint64_t identity);
    Token SubmitImpl(int fd, void* buffer, size_t bytes, off_t offset,
                     OptionalCompactionIo* optional_io,
                     IoRetryContext* invocation_owner,
                     IoRetryContext* completion_owner, size_t max_transfer_bytes);
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace axiom
