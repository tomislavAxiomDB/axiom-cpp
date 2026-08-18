#ifndef AXIOM_FLUSH_SORT_EXECUTOR_H
#define AXIOM_FLUSH_SORT_EXECUTOR_H

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

#include "memtable.h"

namespace axiom {

// Database-wide, bounded executor for the independent per-shard sort phase of
// a memtable flush. A shared pool is deliberate: creating threads in every
// FlushMemtables call multiplies runnable threads by the number of concurrent
// flushes and makes the configured flush-thread limit meaningless.
class FlushSortExecutor {
public:
    explicit FlushSortExecutor(size_t thread_count);
    ~FlushSortExecutor();

    FlushSortExecutor(const FlushSortExecutor&) = delete;
    FlushSortExecutor& operator=(const FlushSortExecutor&) = delete;

    // Returns one snapshot per input, in input order. The memtables must remain
    // sealed and alive until every returned snapshot is destroyed.
    std::vector<MemtableSnapshot> BuildSortedSnapshots(
        const std::vector<Memtable*>& memtables);

    size_t thread_count() const noexcept { return thread_count_; }

private:
    struct Batch {
        std::mutex mutex;
        std::condition_variable completed;
        size_t remaining = 0;
        std::exception_ptr first_error;
    };

    struct Task {
        const Memtable* memtable = nullptr;
        std::vector<MemtableSnapshot>* output = nullptr;
        size_t output_index = 0;
        Batch* batch = nullptr;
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
