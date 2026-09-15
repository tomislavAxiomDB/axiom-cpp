#ifndef AXIOM_COMPACTION_ROUTE_PIPELINE_H
#define AXIOM_COMPACTION_ROUTE_PIPELINE_H

#include <atomic>
#include <chrono>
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

#include "scan_merge_admission.h"

namespace axiom {

// A fixed database-owned CPU pool for route relocation. Merge range workers
// publish readable output frontiers and enqueue bounded work here, then return
// immediately to parsing and direct I/O. TRLMap's per-chunk locks remain the
// mutation ownership boundary. The compaction coordinator may serialize its
// own successive tasks for one high-hash domain so queued frontiers consolidate
// before they reach this otherwise domain-agnostic executor.
class CompactionRoutePipeline {
public:
    struct Batch {
        std::mutex mutex;
        std::condition_variable completed;
        uint64_t outstanding = 0;
        std::exception_ptr first_error;
        // Protected by queue_mutex_. This is executor scheduling state, not
        // completion state: workers use it to share lanes across independent
        // route batches without imposing a per-batch concurrency cap.
        size_t active = 0;
    };
    using BatchHandle = std::shared_ptr<Batch>;

    struct Stats {
        uint64_t workers = 0;
        uint64_t submitted = 0;
        uint64_t completed = 0;
        uint64_t active = 0;
        uint64_t peak_active = 0;
        uint64_t peak_queued = 0;
        uint64_t queue_wait_ns = 0;
        uint64_t max_queue_wait_ns = 0;
        uint64_t worker_wall_ns = 0;
        uint64_t worker_cpu_ns = 0;
        uint64_t scratch_live_bytes = 0;
        uint64_t scratch_peak_bytes = 0;
        uint64_t scratch_write_bytes = 0;
        uint64_t scratch_read_bytes = 0;
        // Existing range threads borrowed at idle task boundaries, not new
        // workers. active/peak_active and CPU/wall include these helpers;
        // workers remains the guaranteed dedicated route-thread count.
        uint64_t helper_tasks = 0;
        uint64_t helper_active = 0;
        uint64_t helper_peak_active = 0;
    };

    // Database-wide live reservation ledger for compaction route memory.
    // `scratch_*` is memory outside TRLMap/Rinne and therefore belongs in
    // physical SEG accounting. The map components share the same admission
    // gate, but are reported only as diagnostics: their actual residency is
    // already present in Rinne RSS and adding them again would double count.
    struct RouteMemoryStats {
        uint64_t sequence = 0;
        uint64_t scratch_reserved_live_bytes = 0;
        uint64_t scratch_reserved_peak_bytes = 0;
        uint64_t map_debt_reserved_live_bytes = 0;
        uint64_t map_debt_reserved_peak_bytes = 0;
        uint64_t map_transient_reserved_live_bytes = 0;
        uint64_t map_transient_reserved_peak_bytes = 0;
        uint64_t gate_reserved_live_bytes = 0;
        uint64_t gate_reserved_peak_bytes = 0;
    };

    // The optional wakeup runs after accepted work is unlocked. It must not
    // throw, and its captured state must outlive this pipeline's destruction.
    explicit CompactionRoutePipeline(size_t worker_count,
                                    std::function<void()> helper_wakeup = {});
    ~CompactionRoutePipeline();

    CompactionRoutePipeline(const CompactionRoutePipeline&) = delete;
    CompactionRoutePipeline& operator=(const CompactionRoutePipeline&) = delete;

    BatchHandle CreateBatch() const;
    void Submit(const BatchHandle& batch, std::function<void()> task);
    void Wait(const BatchHandle& batch);
    // Worker-only fork/join for disjoint pieces of an already admitted domain.
    // The calling worker executes queued children itself before waiting, so
    // even a pool full of parent tasks cannot deadlock waiting for its pool.
    // Child callbacks must be independent; all submitted children drain before
    // an exception escapes. The caller retains and accounts their shared data.
    // Idle range workers may execute a child, but never the parent/join.
    // A borrowed child's nested cooperative call executes serially in place.
    void RunCooperatively(size_t task_count,
                          const std::function<void(size_t)>& task);
    // Account the complete lifetime of disposable direct-I/O route scratch.
    // Writes become live only after the aligned syscall completes; bytes stop
    // being live only after the backing directory entry is gone.
    void AccountScratchWrite(uint64_t bytes) noexcept;
    void AccountScratchRead(uint64_t bytes) noexcept;
    void AccountScratchUnlink(uint64_t bytes) noexcept;
    void AccountRouteMemory(uint64_t scratch_bytes,
                            uint64_t map_debt_bytes,
                            uint64_t map_transient_bytes) noexcept;
    void ReleaseRouteMemory(uint64_t scratch_bytes,
                            uint64_t map_debt_bytes,
                            uint64_t map_transient_bytes) noexcept;
    RouteMemoryStats GetRouteMemoryStats() const noexcept;
    size_t worker_count() const noexcept { return workers_.size(); }
    // Advisory admission hint, never a correctness/memory permit. Count queued
    // work as well as running parents/children; active workers alone miss jobs
    // about to fan out. Reading completions first conservatively includes work
    // that finishes during this sample. A concurrent submission can still race
    // the hint, so all actual work uses the ordinary executor and byte gate.
    uint64_t pending_tasks() const noexcept {
        const uint64_t completed = completed_.load(std::memory_order_relaxed);
        const uint64_t submitted = submitted_.load(std::memory_order_relaxed);
        return submitted >= completed ? submitted - completed : UINT64_MAX;
    }
    Stats GetStats() const noexcept;
    // Fixed database-wide scan/write feedback, independent of the transient
    // route-memory gate. Journals and foreground scans share this lifetime.
    ScanMergeAdmission& scan_admission() noexcept { return scan_admission_; }
    const ScanMergeAdmission& scan_admission() const noexcept {
        return scan_admission_;
    }

private:
    friend class CompactionExecutor;
    // Only idle executor workers may help, with no executor locks held.
    // They run independent cooperative children, never a whole parent/join.
    bool TryExecuteOne();
    bool HasHelperWork() const noexcept {
        return helper_queued_.load(std::memory_order_seq_cst) != 0;
    }

    struct WorkItem {
        BatchHandle batch;
        std::function<void()> task;
        std::chrono::steady_clock::time_point submitted;
        bool helper_eligible = false;
    };
    static_assert(sizeof(WorkItem) <= 4096,
                  "route task controls must fit their existing control page");

    void SubmitImpl(const BatchHandle& batch, std::function<void()> task,
                    bool helper_eligible);
    void WorkerMain();
    WorkItem TakeWorkLocked(bool helper_only = false);
    void Execute(const WorkItem& item, bool helper);
    void NotifyHelpers() noexcept;
    static void Complete(const BatchHandle& batch, std::exception_ptr error);

    ScanMergeAdmission scan_admission_;
    const std::function<void()> helper_wakeup_;
    std::mutex queue_mutex_;
    std::condition_variable available_;
    std::deque<WorkItem> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;

    std::atomic<uint64_t> submitted_{0};
    std::atomic<uint64_t> completed_{0};
    std::atomic<uint64_t> active_{0};
    std::atomic<uint64_t> peak_active_{0};
    std::atomic<uint64_t> queued_{0};
    std::atomic<uint64_t> peak_queued_{0};
    std::atomic<uint64_t> queue_wait_ns_{0};
    std::atomic<uint64_t> max_queue_wait_ns_{0};
    std::atomic<uint64_t> worker_wall_ns_{0};
    std::atomic<uint64_t> worker_cpu_ns_{0};
    std::atomic<uint64_t> scratch_live_bytes_{0};
    std::atomic<uint64_t> scratch_peak_bytes_{0};
    std::atomic<uint64_t> scratch_write_bytes_{0};
    std::atomic<uint64_t> scratch_read_bytes_{0};
    // Only independent queued children can wake/occupy idle range workers.
    std::atomic<uint64_t> helper_queued_{0};
    std::atomic<uint64_t> helper_tasks_{0};
    std::atomic<uint64_t> helper_active_{0};
    std::atomic<uint64_t> helper_peak_active_{0};

    mutable std::mutex route_memory_mutex_;
    RouteMemoryStats route_memory_;
};

}  // namespace axiom

#endif  // AXIOM_COMPACTION_ROUTE_PIPELINE_H
