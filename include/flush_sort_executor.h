#ifndef AXIOM_FLUSH_SORT_EXECUTOR_H
#define AXIOM_FLUSH_SORT_EXECUTOR_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "memtable.h"
#include "io_retry.h"

namespace axiom {

// Database-wide, bounded executor for per-shard sorting and independent flush
// production ranges. A shared pool is deliberate: creating threads in every
// FlushMemtables call multiplies runnable threads by the number of concurrent
// flushes and makes the configured flush-thread limit meaningless.
class FlushSortExecutor {
public:
    explicit FlushSortExecutor(size_t thread_count);
    ~FlushSortExecutor();

    FlushSortExecutor(const FlushSortExecutor&) = delete;
    FlushSortExecutor& operator=(const FlushSortExecutor&) = delete;

    // Returns one snapshot per input, in input order. The memtables must remain
    // sealed and alive until every returned snapshot is destroyed. If requested,
    // each worker also measures the maximum key length while collecting its
    // existing snapshot pointers (zero for empty shards). This borrows one
    // scalar output per input, not another record pass, array or dispatch.
    std::vector<MemtableSnapshot> BuildSortedSnapshots(
        const std::vector<Memtable*>& memtables,
        std::vector<size_t>* max_key_lengths = nullptr,
        const VersionRetention* retention = nullptr);

    // Enqueue every ordinal transactionally, then invoke coordinator on this
    // caller while workers execute task. Return/rethrow only after ALL tasks
    // finish: the borrowed functions and their captured state must live until
    // then. Enqueue failure removes this batch's unpublished queue suffix and
    // never invokes coordinator. Coordinator errors take precedence over task
    // errors after the join. Callbacks must notify/cancel their own application
    // state before throwing if their peers depend on it; the executor cannot
    // manufacture those application-specific wakeups.
    //
    // This is an external-caller API, not a nested worker dispatch. A nonempty
    // batch requires actual workers (thread_count >= 2); the inline-only sort
    // configuration refuses it rather than running a task before its required
    // coordinator. An empty batch invokes coordinator exactly once.
    // Optional count-element output measures each ordinal from the committed
    // enqueue (while holding the queue lock) to its worker starting execution.
    // Each worker writes only its own element; the caller may inspect the array
    // after the join, including when a callback throws. No output is written
    // if enqueue fails. Storage must remain alive through this call.
    void RunCoordinated(size_t count,
                        const std::function<void(size_t)>& task,
                        const std::function<void()>& coordinator,
                        uint64_t* queue_wait_ns = nullptr);

    size_t thread_count() const noexcept { return thread_count_; }

private:
    struct Batch {
        IoRetryContext* retry_context = current_io_retry_context;
        IoRetryJob* retry_job = current_io_retry_job;
        std::mutex mutex;
        std::condition_variable completed;
        size_t remaining = 0;
        std::exception_ptr first_error;
        std::chrono::steady_clock::time_point enqueued_at;
        uint64_t* queue_wait_ns = nullptr;
    };

    struct Task {
        const Memtable* memtable = nullptr;
        std::vector<MemtableSnapshot>* output = nullptr;
        size_t output_index = 0;
        Batch* batch = nullptr;
        // Null preserves the existing snapshot task. Generic tasks borrow one
        // function per batch rather than allocating a function per ordinal.
        const std::function<void(size_t)>* function = nullptr;
        std::vector<size_t>* max_key_lengths = nullptr;
        const VersionRetention* retention = nullptr;
    };

    void WorkerMain();
    static void CompleteTask(Batch* batch, std::exception_ptr error);

    std::mutex queue_mutex_;
    std::condition_variable work_available_;
    std::deque<Task> queue_;
    bool stopping_ = false;
    size_t thread_count_ = 0;
    std::vector<std::thread> workers_;
};

}  // namespace axiom

#endif  // AXIOM_FLUSH_SORT_EXECUTOR_H
