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
    const std::vector<Memtable*>& memtables,
    std::vector<size_t>* max_key_lengths, const VersionRetention* retention) {
    std::vector<MemtableSnapshot> snapshots(memtables.size());
    if (max_key_lengths != nullptr) max_key_lengths->assign(memtables.size(), 0);
    if (memtables.empty()) return snapshots;

    if (workers_.empty()) {
        for (size_t i = 0; i < memtables.size(); ++i) {
            if (memtables[i] == nullptr) {
                throw std::invalid_argument("null memtable in flush sort batch");
            }
            auto* length = max_key_lengths != nullptr ? &(*max_key_lengths)[i] : nullptr;
            snapshots[i] = retention
                ? memtables[i]->SnapshotSortedWithHistory(*retention, length)
                : memtables[i]->SnapshotSorted(length);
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
                queue_.push_back(Task{memtables[i], &snapshots, i, &batch,
                                      nullptr, max_key_lengths, retention});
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

void FlushSortExecutor::RunCoordinated(
    size_t count, const std::function<void(size_t)>& task,
    const std::function<void()>& coordinator, uint64_t* queue_wait_ns) {
    if (!coordinator || (count != 0 && !task)) {
        throw std::invalid_argument("empty coordinated flush callback");
    }
    if (count == 0) {
        coordinator();
        return;
    }
    if (workers_.empty()) {
        throw std::invalid_argument(
            "coordinated flush requires at least two configured workers");
    }

    Batch batch;
    {
        // No worker or concurrent submitter can observe this prefix until it
        // is complete. In particular an allocation refusal must not release a
        // task that could wait forever for a coordinator we never entered.
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stopping_) {
            throw std::runtime_error("flush sort executor is stopping");
        }
        size_t appended = 0;
        try {
            for (size_t ordinal = 0; ordinal < count; ++ordinal) {
                queue_.push_back(Task{nullptr, nullptr, ordinal, &batch, &task});
                ++appended;
            }
        } catch (...) {
            while (appended != 0) {
                queue_.pop_back();
                --appended;
            }
            throw;
        }
        batch.remaining = count;
        batch.queue_wait_ns = queue_wait_ns;
        if (queue_wait_ns != nullptr)
            batch.enqueued_at = std::chrono::steady_clock::now();
    }
    work_available_.notify_all();

    std::exception_ptr coordinator_error;
    try {
        coordinator();
    } catch (...) {
        coordinator_error = std::current_exception();
    }
    std::exception_ptr worker_error;
    {
        std::unique_lock<std::mutex> lock(batch.mutex);
        batch.completed.wait(lock, [&batch] { return batch.remaining == 0; });
        worker_error = batch.first_error;
    }
    if (coordinator_error) std::rethrow_exception(coordinator_error);
    if (worker_error) std::rethrow_exception(worker_error);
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
            if (task.batch->queue_wait_ns != nullptr)
                task.batch->queue_wait_ns[task.output_index] =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - task.batch->enqueued_at).count();
            IoRetryScope retry_scope(task.batch->retry_context, task.batch->retry_job);
            // The parent flush scope already accounts this interval's wall
            // time. Charge only delegated on-CPU time here so nested parallel
            // work is visible without double-counting wall time.
            CpuOnlyScope cpu(CpuAccount::kFlushWork);
            if (task.function != nullptr)
                (*task.function)(task.output_index);
            else {
                auto* length = task.max_key_lengths != nullptr
                    ? &(*task.max_key_lengths)[task.output_index] : nullptr;
                (*task.output)[task.output_index] = task.retention
                    ? task.memtable->SnapshotSortedWithHistory(*task.retention, length)
                    : task.memtable->SnapshotSorted(length);
            }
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
