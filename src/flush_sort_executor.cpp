#include "flush_sort_executor.h"

#include <pthread.h>

#include <stdexcept>

#include "io_account.h"
#include "vma_name.h"

namespace axiom {

FlushSortExecutor::FlushSortExecutor(size_t thread_count) {
    if (thread_count == 0) {
        throw std::invalid_argument("FlushSortExecutor requires at least one worker");
    }

    thread_count_ = thread_count;
    // A one-way handoff cannot add parallelism. Keep the serial case inline so
    // small embedders do not pay a queue, wakeup, and context switch per flush.
    if (thread_count == 1) return;

    workers_.reserve(thread_count);
    try {
        for (size_t i = 0; i < thread_count; ++i) {
            workers_.emplace_back(&FlushSortExecutor::WorkerMain, this);
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            stopping_ = true;
        }
        work_available_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) worker.join();
        }
        throw;
    }
}

FlushSortExecutor::~FlushSortExecutor() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        stopping_ = true;
    }
    work_available_.notify_all();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
}

std::vector<MemtableSnapshot> FlushSortExecutor::BuildSortedSnapshots(
    const std::vector<Memtable*>& memtables) {
    std::vector<MemtableSnapshot> snapshots(memtables.size());
    if (memtables.empty()) return snapshots;

    if (workers_.empty()) {
        for (size_t i = 0; i < memtables.size(); ++i) {
            if (memtables[i] == nullptr) {
                throw std::invalid_argument("null memtable in flush sort batch");
            }
            snapshots[i] = memtables[i]->SnapshotSorted();
        }
        return snapshots;
    }

    Batch batch;
    std::exception_ptr submit_error;
    {
        // Hold the queue lock across the whole batch so no worker can finish a
        // task before remaining reflects every successfully enqueued task.
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stopping_) {
            throw std::runtime_error("flush sort executor is stopping");
        }
        try {
            for (size_t i = 0; i < memtables.size(); ++i) {
                if (memtables[i] == nullptr) {
                    throw std::invalid_argument("null memtable in flush sort batch");
                }
                queue_.push_back(Task{memtables[i], &snapshots, i, &batch});
                ++batch.remaining;
            }
        } catch (...) {
            // Tasks already inserted remain valid: this stack frame waits for
            // them before propagating the enqueue/allocation failure.
            submit_error = std::current_exception();
        }
    }
    work_available_.notify_all();

    std::exception_ptr worker_error;
    {
        std::unique_lock<std::mutex> lock(batch.mutex);
        batch.completed.wait(lock, [&batch] { return batch.remaining == 0; });
        worker_error = batch.first_error;
    }
    if (submit_error) std::rethrow_exception(submit_error);
    if (worker_error) std::rethrow_exception(worker_error);
    return snapshots;
}

void FlushSortExecutor::WorkerMain() {
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), "axiom-flsort");
#endif
    NameCurrentThreadStack();
    while (true) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            work_available_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                if (stopping_) return;
                continue;
            }
            task = queue_.front();
            queue_.pop_front();
        }

        std::exception_ptr error;
        try {
            // The parent flush scope already accounts this interval's wall
            // time. Charge only delegated on-CPU time here so nested parallel
            // work is visible without double-counting wall time.
            CpuOnlyScope cpu(CpuAccount::kFlushWork);
            (*task.output)[task.output_index] = task.memtable->SnapshotSorted();
        } catch (...) {
            error = std::current_exception();
        }
        CompleteTask(task.batch, error);
    }
}

void FlushSortExecutor::CompleteTask(Batch* batch, std::exception_ptr error) {
    std::lock_guard<std::mutex> lock(batch->mutex);
    if (error && !batch->first_error) batch->first_error = error;
    if (--batch->remaining == 0) batch->completed.notify_one();
}

}  // namespace axiom
