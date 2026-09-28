#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sys/types.h>

namespace axiom {
class OptionalCompactionIo;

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
        // Diagnostic witness published after the final pending-queue check.
        bool waiting_for_events = false;
    };

    explicit CompactionReadPipeline(size_t max_inflight);
    ~CompactionReadPipeline();
    CompactionReadPipeline(const CompactionReadPipeline&) = delete;
    CompactionReadPipeline& operator=(const CompactionReadPipeline&) = delete;

    bool available() const noexcept;
    Token Submit(int fd, void* buffer, size_t bytes, off_t offset,
                 OptionalCompactionIo* optional_io = nullptr);
    ssize_t Wait(Token token);
    Stats GetStats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace axiom
