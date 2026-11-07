#include "compaction_executor.h"
#include "compaction_read_pipeline.h"
#include "compaction_route_pipeline.h"
#include "vma_name.h"

#include <pthread.h>

#include <chrono>
#include <cstdlib>
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace axiom {

namespace {
std::exception_ptr ReportDispatchFailure(
    std::exception_ptr failure,
    const CompactionExecutor::DispatchFailure& callback) noexcept {
    if (callback) {
        try { callback(failure); }
        catch (...) { return std::current_exception(); }
    }
    return failure;
}
} // namespace

CompactionExecutor::CompactionExecutor(size_t thread_count,
                                       size_t partition_parallelism,
                                       size_t max_merge_fan_in,
                                       OptionalCompactionMode mode,
                                       DiagnosticContext diagnostics)
    : diagnostics_(diagnostics), thread_count_(thread_count),
      partition_parallelism_(std::max<size_t>(1, partition_parallelism)),
      mode_(mode) {
    (void)OptionalCompactionModeName(mode);
    if (thread_count == 0)
        throw std::invalid_argument("CompactionExecutor requires at least one worker");
    if (max_merge_fan_in == 0)
        throw std::invalid_argument("CompactionExecutor requires non-zero merge fan-in");

    // CPU range concurrency and input-read concurrency are independent. A
    // range worker can expose one asynchronous cursor read for every input run.
    // The ring is therefore bounded by structural merge demand, not by CPU
    // topology or the adaptive device issue depth. IoScheduler independently
    // admits those concrete operations against the measured device curve.
    if (thread_count > std::numeric_limits<size_t>::max() / max_merge_fan_in)
        throw std::overflow_error("compaction read-pipeline capacity overflow");
    read_pipeline_ = std::make_unique<CompactionReadPipeline>(
        thread_count * max_merge_fan_in, diagnostics_.context());
    // Route relocation is CPU work independent of the four range merges. Use
    // the machine contexts not occupied by those range workers; actual TRLMap
    // chunk locks resolve collisions, so this pool does not need synthetic
    // domain ownership. On a saturated small machine retain one route worker
    // so a range worker can always hand work off without a fork/join cycle.
    const size_t hardware_threads =
        std::max<size_t>(1, std::thread::hardware_concurrency());
    const size_t route_workers = hardware_threads > thread_count
        ? hardware_threads - thread_count : 1;
    route_pipeline_ = std::make_unique<CompactionRoutePipeline>(
        route_workers, [this]() noexcept { WakeIdleWorkers(); });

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
    if (read_pipeline_ != nullptr && read_pipeline_->available()) {
        const auto stats = read_pipeline_->GetStats();
        diagnostics_.Log(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[compaction-read-pipeline] capacity=" << stats.capacity
                      << " peak-kernel-inflight=" << stats.peak_kernel_inflight
                      << " submitted=" << stats.submitted
                      << " completed=" << stats.completed
                      << " active=" << stats.active << std::endl;
        });
    }
    if (route_pipeline_ != nullptr) {
        const auto stats = route_pipeline_->GetStats();
        diagnostics_.Log(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[compaction-route-pipeline] workers=" << stats.workers
                      << " submitted=" << stats.submitted
                      << " completed=" << stats.completed
                      << " active=" << stats.active
                      << " peak-active=" << stats.peak_active
                      << " helper-tasks=" << stats.helper_tasks
                      << " helper-active=" << stats.helper_active
                      << " helper-peak-active=" << stats.helper_peak_active
                      << " peak-queued=" << stats.peak_queued
                      << " queue-wait=" << stats.queue_wait_ns / 1e9 << "s"
                      << " max-queue-wait=" << stats.max_queue_wait_ns / 1e6
                      << "ms worker-wall=" << stats.worker_wall_ns / 1e9 << "s"
                      << " worker-cpu=" << stats.worker_cpu_ns / 1e9 << "s"
                      << " scratch-live-bytes=" << stats.scratch_live_bytes
                      << " scratch-peak-bytes=" << stats.scratch_peak_bytes
                      << " scratch-write-bytes=" << stats.scratch_write_bytes
                      << " scratch-read-bytes=" << stats.scratch_read_bytes
                      << std::endl;
        });
    }
}

std::shared_ptr<CompactionExecutor::Batch> CompactionExecutor::CreateBatch(
    const std::function<void(size_t)>& task, WorkClass work_class,
    const DispatchFailure& on_dispatch_failure) {
    try { return std::make_shared<Batch>(task, work_class); }
    catch (...) {
        std::rethrow_exception(ReportDispatchFailure(
            std::current_exception(), on_dispatch_failure));
    }
}

void CompactionExecutor::Run(
    size_t task_count, const std::function<void(size_t)>& task,
    WorkClass work_class, const DispatchFailure& on_dispatch_failure) {
    DiagnosticScope diagnostic_scope(diagnostics_.context());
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

    auto batch = CreateBatch(task, work_class, on_dispatch_failure);
    std::exception_ptr submit_error;
    std::unique_lock<std::mutex> batch_lock(batch->mutex);
    {
        // Workers cannot observe this batch until its successfully queued
        // item count is final. If allocation fails partway through, the
        // submitted prefix still drains before the error escapes.
        std::lock_guard<std::mutex> lock(queue_mutex_);
        try {
            if (stopping_)
                throw std::runtime_error("compaction executor is stopping");
            for (size_t ordinal = 0; ordinal < task_count; ++ordinal) {
                queue_.push_back(WorkItem{batch, ordinal});
                ++batch->remaining;
                queued_tasks_.fetch_add(1, std::memory_order_relaxed);
            }
        } catch (...) {
            submit_error = std::current_exception();
        }
    }
    work_available_.notify_all();

    if (submit_error) {
        batch_lock.unlock();
        submit_error = ReportDispatchFailure(submit_error, on_dispatch_failure);
        batch_lock.lock();
    }

    std::exception_ptr worker_error;
    batch->completed.wait(batch_lock, [&batch] { return batch->remaining == 0; });
    worker_error = batch->first_error;
    if (submit_error) std::rethrow_exception(submit_error);
    if (worker_error) std::rethrow_exception(worker_error);
}

void CompactionExecutor::RunGated(
    size_t task_count, const std::function<void(size_t)>& task,
    WorkClass work_class, const DispatchGate& gate,
    const DispatchFailure& on_dispatch_failure) {
    DiagnosticScope diagnostic_scope(diagnostics_.context());
    if (!gate) { Run(task_count, task, work_class, on_dispatch_failure); return; }
    if (task_count == 0) return;
    if (!task) throw std::invalid_argument("CompactionExecutor received an empty task");

    batches_.fetch_add(1, std::memory_order_relaxed);
    tasks_.fetch_add(task_count, std::memory_order_relaxed);

    if (workers_.empty()) {
        // Inline execution is already one range at a time.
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

    auto batch = CreateBatch(task, work_class, on_dispatch_failure);
    size_t submitted = 0;
    std::exception_ptr submit_error;
    auto submit_one = [&] {
        // Same lock order as Run: batch mutex (held by the caller), then queue.
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (stopping_)
                throw std::runtime_error("compaction executor is stopping");
            queue_.push_back(WorkItem{batch, submitted});
            ++batch->remaining;
            queued_tasks_.fetch_add(1, std::memory_order_relaxed);
        }
        ++submitted;
        work_available_.notify_all();
    };
    std::unique_lock<std::mutex> batch_lock(batch->mutex);
    try {
        submit_one();
        while (submitted < task_count) {
            // remaining = submitted ranges not yet complete (queued or running).
            const size_t running = batch->remaining;
            batch_lock.unlock();
            bool admit = false;
            try { admit = gate(submitted, running, task_count); }
            catch (...) { batch_lock.lock(); throw; }
            batch_lock.lock();
            if (admit) { submit_one(); continue; }
            const size_t before = batch->remaining;
            batch->completed.wait_for(batch_lock, std::chrono::nanoseconds(kGateRecheckNs),
                [&] { return batch->remaining < before; });
        }
    } catch (...) {
        submit_error = std::current_exception();
    }

    if (submit_error) {
        batch_lock.unlock();
        submit_error = ReportDispatchFailure(submit_error, on_dispatch_failure);
        batch_lock.lock();
    }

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
        partition_parallelism_,
        queued_tasks_.load(std::memory_order_relaxed),
        optional_workers_.load(std::memory_order_relaxed),
        peak_optional_workers_.load(std::memory_order_relaxed),
    };
}

std::deque<CompactionExecutor::WorkItem>::iterator
CompactionExecutor::FindRunnableLocked() {
    auto best = queue_.end();
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
        if (mode_ == OptionalCompactionMode::kLegacy) {
            if (best == queue_.end() || it->batch->active < best->batch->active)
                best = it;
            continue;
        }
        const bool optional = it->batch->work_class == WorkClass::kOptional;
        if (optional && optional_workers_.load(std::memory_order_relaxed) >=
                            optional_worker_limit()) continue;
        const bool best_optional = best != queue_.end() &&
            best->batch->work_class == WorkClass::kOptional;
        if (best == queue_.end() || (best_optional && !optional) ||
            (best_optional == optional && it->batch->active < best->batch->active))
            best = it;
    }
    return best;
}

void CompactionExecutor::WakeIdleWorkers() noexcept {
    // SC registration precedes the sleeper's queued predicate. If publication
    // wins first, that predicate sees it; otherwise we see the registration.
    // The executor mutex closes the predicate-to-wait notification window.
    if (idle_helpers_.load(std::memory_order_seq_cst) == 0) return;
    std::lock_guard<std::mutex> lock(queue_mutex_);
    work_available_.notify_all();
}

void CompactionExecutor::WorkerMain() {
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), "axiom-part");
#endif
    NameCurrentThreadStack();
    while (true) {
        WorkItem item;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            idle_helpers_.fetch_add(1, std::memory_order_seq_cst);
            work_available_.wait(lock, [this] {
                return (stopping_ && queue_.empty()) || FindRunnableLocked() != queue_.end() ||
                       route_pipeline_->HasHelperWork();
            });
            idle_helpers_.fetch_sub(1, std::memory_order_seq_cst);
            auto runnable = FindRunnableLocked();
            if (runnable == queue_.end()) {
                if (stopping_ && queue_.empty()) return;
                // The eligible child queue may already have drained. Never
                // acquire it under this mutex, nor help from inside Execute.
                // Whole route parents stay on their dedicated pool; return to
                // range selection after one independently runnable child.
                lock.unlock();
                route_pipeline_->TryExecuteOne();
                continue;
            }
            // Required work wins; within each class retain least-active batch
            // fairness and FIFO ties. Selection and ownership are atomic.
            item = std::move(*runnable);
            queue_.erase(runnable);
            queued_tasks_.fetch_sub(1, std::memory_order_relaxed);
            ++item.batch->active;
            if (item.batch->work_class == WorkClass::kOptional) {
                const auto active = optional_workers_.fetch_add(1, std::memory_order_relaxed) + 1;
                peak_optional_workers_.store(std::max(active,
                    peak_optional_workers_.load(std::memory_order_relaxed)), std::memory_order_relaxed);
            }
        }
        Execute(item);
    }
}

void CompactionExecutor::Execute(const WorkItem& item) {
    DiagnosticScope diagnostic_scope(diagnostics_.context());
    std::exception_ptr error;
    WorkerEntered();
    try {
        item.batch->function(item.ordinal);
    } catch (...) {
        error = std::current_exception();
    }
    WorkerLeft();
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (item.batch->active == 0) std::abort();
        --item.batch->active;
        if (item.batch->work_class == WorkClass::kOptional &&
            optional_workers_.fetch_sub(1, std::memory_order_relaxed) == 0) std::abort();
    }
    work_available_.notify_all();
    Complete(item.batch, error);
}

void CompactionExecutor::Complete(const std::shared_ptr<Batch>& batch,
                                  std::exception_ptr error) {
    std::lock_guard<std::mutex> lock(batch->mutex);
    if (error && !batch->first_error) batch->first_error = error;
    if (batch->remaining == 0) std::abort();
    // Every completion wakes the coordinator: a gated batch re-evaluates its
    // dispatch gate per finished range; Run's predicate ignores early wakes.
    --batch->remaining;
    batch->completed.notify_one();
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
