#include "compaction_executor.h"

#include <pthread.h>

#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace axiom {

CompactionExecutor::CompactionExecutor(size_t thread_count)
    : thread_count_(thread_count) {
    if (thread_count == 0)
        throw std::invalid_argument("CompactionExecutor requires at least one worker");

    // The coordinator is the worker in the serial case. This avoids a pure
    // handoff with no possible parallelism and keeps tiny embedders cheap.
    if (thread_count == 1) return;

    workers_.reserve(thread_count);
    try {
        for (size_t i = 0; i < thread_count; ++i)
            workers_.emplace_back(&CompactionExecutor::WorkerMain, this);
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            stopping_ = true;
        }
        work_available_.notify_all();
        for (std::thread& worker : workers_)
            if (worker.joinable()) worker.join();
        throw;
    }
}

CompactionExecutor::~CompactionExecutor() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        stopping_ = true;
    }
    work_available_.notify_all();
    for (std::thread& worker : workers_)
        if (worker.joinable()) worker.join();
}

void CompactionExecutor::Run(
    size_t task_count, const std::function<void(size_t)>& task) {
    if (task_count == 0) return;
    if (!task) throw std::invalid_argument("CompactionExecutor received an empty task");

    batches_.fetch_add(1, std::memory_order_relaxed);
    tasks_.fetch_add(task_count, std::memory_order_relaxed);

    if (workers_.empty()) {
        for (size_t ordinal = 0; ordinal < task_count; ++ordinal) {
            WorkerEntered();
            try {
                task(ordinal);
            } catch (...) {
                WorkerLeft();
                throw;
            }
            WorkerLeft();
        }
        return;
    }

    auto batch = std::make_shared<Batch>(task);
    std::exception_ptr submit_error;
    std::unique_lock<std::mutex> batch_lock(batch->mutex);
    {
        // Workers cannot observe this batch until its successfully queued
        // item count is final. If allocation fails partway through, the
        // submitted prefix still drains before the error escapes.
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stopping_)
            throw std::runtime_error("compaction executor is stopping");
        try {
            for (size_t ordinal = 0; ordinal < task_count; ++ordinal) {
                queue_.push_back(WorkItem{batch, ordinal});
                ++batch->remaining;
            }
        } catch (...) {
            submit_error = std::current_exception();
        }
    }
    work_available_.notify_all();

    std::exception_ptr worker_error;
    batch->completed.wait(batch_lock, [&batch] { return batch->remaining == 0; });
    worker_error = batch->first_error;
    if (submit_error) std::rethrow_exception(submit_error);
    if (worker_error) std::rethrow_exception(worker_error);
}

CompactionExecutor::Stats CompactionExecutor::GetStats() const noexcept {
    return {
        active_workers_.load(std::memory_order_relaxed),
        peak_workers_.load(std::memory_order_relaxed),
        batches_.load(std::memory_order_relaxed),
        tasks_.load(std::memory_order_relaxed),
    };
}

void CompactionExecutor::WorkerMain() {
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), "axiom-part");
#endif
    while (true) {
        WorkItem item;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            work_available_.wait(lock, [this] {
                return stopping_ || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stopping_) return;
                continue;
            }
            item = std::move(queue_.front());
            queue_.pop_front();
        }
        Execute(item);
    }
}

void CompactionExecutor::Execute(const WorkItem& item) {
    std::exception_ptr error;
    WorkerEntered();
    try {
        item.batch->function(item.ordinal);
    } catch (...) {
        error = std::current_exception();
    }
    WorkerLeft();
    Complete(item.batch, error);
}

void CompactionExecutor::Complete(const std::shared_ptr<Batch>& batch,
                                  std::exception_ptr error) {
    std::lock_guard<std::mutex> lock(batch->mutex);
    if (error && !batch->first_error) batch->first_error = error;
    if (batch->remaining == 0) std::abort();
    if (--batch->remaining == 0) batch->completed.notify_one();
}

void CompactionExecutor::WorkerEntered() {
    const uint64_t active =
        active_workers_.fetch_add(1, std::memory_order_relaxed) + 1;
    uint64_t peak = peak_workers_.load(std::memory_order_relaxed);
    while (active > peak &&
           !peak_workers_.compare_exchange_weak(
               peak, active, std::memory_order_relaxed)) {}
}

void CompactionExecutor::WorkerLeft() {
    const uint64_t active =
        active_workers_.fetch_sub(1, std::memory_order_relaxed);
    if (active == 0) std::abort();
}

}  // namespace axiom
