#ifndef AXIOM_COMPACTION_EXECUTOR_H
#define AXIOM_COMPACTION_EXECUTOR_H

#include "optional_compaction_mode.h"
#include "diagnostic.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace axiom {

class CompactionReadPipeline;
class CompactionRoutePipeline;

// Database-wide bounded executor for the independent key ranges of a single
// logical compaction.  Compaction coordinators submit ordered range ordinals;
// workers may finish them in any order, while CompactRuns assembles and
// publishes their fragments in ordinal (therefore key) order.
//
// Sharing one pool across every in-flight merge is load-bearing: a per-merge
// thread fan-out multiplies runnable threads by the number of eligible tiers
// and makes num_compaction_threads cease to be a concurrency bound.
class CompactionExecutor {
public:
    enum class WorkClass { kRequired, kOptional };
    struct Stats {
        uint64_t active_workers = 0;
        uint64_t peak_workers = 0;
        uint64_t batches = 0;
        uint64_t tasks = 0;
        uint64_t partition_parallelism = 0;
        uint64_t queued_tasks = 0;
        uint64_t optional_workers = 0, peak_optional_workers = 0;
    };

    explicit CompactionExecutor(size_t thread_count,
                                size_t partition_parallelism = 4,
                                size_t max_merge_fan_in = 8,
                                OptionalCompactionMode mode = OptionalCompactionMode::kLegacy,
                                DiagnosticContext diagnostics = {});
    ~CompactionExecutor();

    CompactionExecutor(const CompactionExecutor&) = delete;
    CompactionExecutor& operator=(const CompactionExecutor&) = delete;

    // Runs every ordinal in [0, task_count) exactly once and returns only
    // after the complete batch has finished. The first task exception is
    // rethrown after all siblings complete, so their referenced merge state
    // remains alive until no worker can touch it.
    // Dispatch failures occur before a task is accepted, but earlier tasks may
    // already own retrying I/O. Their owner can stop those retries before the
    // executor joins them. This callback runs once, on the coordinator and
    // outside executor locks; if it throws, that exception replaces the
    // dispatch error only after the accepted prefix drains. Task exceptions
    // are deliberately not passed to this callback.
    using DispatchFailure = std::function<void(std::exception_ptr)>;
    void Run(size_t task_count,
             const std::function<void(size_t)>& task,
             WorkClass work_class = WorkClass::kRequired,
             const DispatchFailure& on_dispatch_failure = {});

    // Range-dispatch pacing. The coordinator submits ordinal 0 at once and
    // each later ordinal only when gate(submitted, running, total) admits
    // it; the gate is re-evaluated after every range completion and at
    // least every kGateRecheckNs. It runs on the coordinator thread, never
    // under an executor lock. A dispatched range runs on an ordinary worker
    // at full speed; pacing never parks a worker. Same completion and
    // exception contract as Run.
    using DispatchGate = std::function<bool(size_t submitted, size_t running, size_t total)>;
    static constexpr uint64_t kGateRecheckNs = 200000000;
    void RunGated(size_t task_count,
                  const std::function<void(size_t)>& task,
                  WorkClass work_class,
                  const DispatchGate& gate,
                  const DispatchFailure& on_dispatch_failure = {});

    // Optional I/O admission may sleep inside a range. Keep one physical
    // range lane outside OPTIONAL ownership, across all optional batches,
    // so a later required merge need not accelerate their unrelated I/O.
    // The lane is still available to required work and independent route
    // helpers. No extra thread, nested range or workspace is created.
    size_t optional_worker_limit() const noexcept {
        return mode_ == OptionalCompactionMode::kPaced && thread_count_ > 1
            ? thread_count_ - 1 : thread_count_;
    }

    size_t thread_count() const noexcept { return thread_count_; }
    // Per-job range decomposition is independent of the database-wide worker
    // bound. Several jobs can use their own ranges concurrently, while one
    // route epoch is not fragmented merely because other lanes are idle.
    size_t partition_parallelism() const noexcept {
        return partition_parallelism_;
    }
    CompactionReadPipeline* read_pipeline() const noexcept {
        return read_pipeline_.get();
    }
    CompactionRoutePipeline* route_pipeline() const noexcept {
        return route_pipeline_.get();
    }
    Stats GetStats() const noexcept;

private:
    DiagnosticOwner diagnostics_;
    struct Batch {
        Batch(std::function<void(size_t)> fn, WorkClass kind)
            : function(std::move(fn)), work_class(kind) {}

        std::function<void(size_t)> function;
        WorkClass work_class;
        std::mutex mutex;
        std::condition_variable completed;
        size_t remaining = 0;
        // Protected by queue_mutex_. This is runnable ownership, not batch
        // completion state (which remains protected by mutex above).
        size_t active = 0;
        std::exception_ptr first_error;
    };

    struct WorkItem {
        std::shared_ptr<Batch> batch;
        size_t ordinal = 0;
    };

    static std::shared_ptr<Batch> CreateBatch(
        const std::function<void(size_t)>& task, WorkClass work_class,
        const DispatchFailure& on_dispatch_failure);

    void WorkerMain();
    std::deque<WorkItem>::iterator FindRunnableLocked();
    void WakeIdleWorkers() noexcept;
    void Execute(const WorkItem& item);
    static void Complete(const std::shared_ptr<Batch>& batch,
                         std::exception_ptr error);
    void WorkerEntered();
    void WorkerLeft();

    std::mutex queue_mutex_;
    std::condition_variable work_available_;
    std::deque<WorkItem> queue_;
    bool stopping_ = false;
    size_t thread_count_ = 0;
    size_t partition_parallelism_ = 1;
    OptionalCompactionMode mode_;
    std::vector<std::thread> workers_;
    // One completion thread for the entire database, with kernel depth equal
    // to the cooperative worker bound. It outlives every worker task.
    std::unique_ptr<CompactionReadPipeline> read_pipeline_;
    // Fixed shared route-work pool for the database. TRLMap's per-chunk locks,
    // rather than executor lanes, serialize colliding mutations.
    // Announced under queue_mutex_ before a worker tests the route predicate.
    // This callback dependency MUST precede route_pipeline_: member teardown
    // and constructor unwinding destroy the pipeline before this counter.
    std::atomic<uint64_t> idle_helpers_{0};
    std::unique_ptr<CompactionRoutePipeline> route_pipeline_;

    std::atomic<uint64_t> active_workers_{0};
    std::atomic<uint64_t> peak_workers_{0};
    std::atomic<uint64_t> batches_{0};
    std::atomic<uint64_t> tasks_{0};
    std::atomic<uint64_t> queued_tasks_{0};
    // Charged under queue_mutex_ at selection, before a worker can block in
    // the task. Atomics allow the existing lock-free diagnostic snapshot.
    std::atomic<uint64_t> optional_workers_{0}, peak_optional_workers_{0};
};

}  // namespace axiom

#endif  // AXIOM_COMPACTION_EXECUTOR_H
