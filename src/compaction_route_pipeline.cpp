#include "compaction_route_pipeline.h"
#include "vma_name.h"

#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <utility>

namespace axiom {

namespace {

thread_local CompactionRoutePipeline* current_route_worker = nullptr;
thread_local bool current_route_helper = false;
thread_local const CompactionRoutePipeline::Batch* current_route_batch = nullptr;

struct RouteWorkerScope {
    RouteWorkerScope(CompactionRoutePipeline* pipeline, bool helper,
                     const CompactionRoutePipeline::Batch* batch)
        : prior(std::exchange(current_route_worker, pipeline)),
          prior_helper(std::exchange(current_route_helper, helper)),
          prior_batch(std::exchange(current_route_batch, batch)) {}
    ~RouteWorkerScope() {
        current_route_worker = prior;
        current_route_helper = prior_helper;
        current_route_batch = prior_batch;
    }
    CompactionRoutePipeline* prior;
    bool prior_helper;
    const CompactionRoutePipeline::Batch* prior_batch;
};

void UpdateMax(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t current = target.load(std::memory_order_relaxed);
    while (value > current &&
           !target.compare_exchange_weak(
               current, value, std::memory_order_relaxed)) {}
}

uint64_t ThreadCpuNs() {
    timespec ts{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

}  // namespace

CompactionRoutePipeline::CompactionRoutePipeline(
    size_t worker_count, std::function<void()> helper_wakeup)
    : helper_wakeup_(std::move(helper_wakeup)) {
    if (worker_count == 0)
        throw std::invalid_argument("compaction route pipeline needs a worker");
    workers_.reserve(worker_count);
    try {
        for (size_t i = 0; i < worker_count; ++i)
            workers_.emplace_back(&CompactionRoutePipeline::WorkerMain, this);
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            stopping_ = true;
        }
        available_.notify_all();
        for (auto& worker : workers_)
            if (worker.joinable()) worker.join();
        throw;
    }
}

CompactionRoutePipeline::~CompactionRoutePipeline() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        stopping_ = true;
    }
    available_.notify_all();
    for (auto& worker : workers_)
        if (worker.joinable()) worker.join();
}

CompactionRoutePipeline::BatchHandle
CompactionRoutePipeline::CreateBatch() const {
    return std::make_shared<Batch>();
}

void CompactionRoutePipeline::Submit(const BatchHandle& batch,
                                     std::function<void()> task) {
    SubmitImpl(batch, std::move(task), false);
}

void CompactionRoutePipeline::SubmitImpl(const BatchHandle& batch,
                                         std::function<void()> task,
                                         bool helper_eligible) {
    if (batch == nullptr || !task)
        throw std::invalid_argument("invalid compaction route work item");

    std::unique_lock<std::mutex> batch_lock(batch->mutex);
    std::unique_lock<std::mutex> queue_lock(queue_mutex_);
    if (stopping_)
        throw std::runtime_error("compaction route pipeline is stopping");
    queue_.push_back(WorkItem{
        batch, std::move(task), std::chrono::steady_clock::now(), helper_eligible});
    ++batch->outstanding;
    submitted_.fetch_add(1, std::memory_order_relaxed);
    const uint64_t queued = queued_.fetch_add(1, std::memory_order_relaxed) + 1;
    // Only children participate in the executor's SC sleep handshake. A
    // parent-only queue cannot wake helpers or make their idle loop spin.
    if (helper_eligible)
        helper_queued_.fetch_add(1, std::memory_order_seq_cst);
    uint64_t peak = peak_queued_.load(std::memory_order_relaxed);
    while (queued > peak &&
           !peak_queued_.compare_exchange_weak(
               peak, queued, std::memory_order_relaxed)) {}
    queue_lock.unlock();
    batch_lock.unlock();
    available_.notify_one();
    if (helper_eligible) NotifyHelpers();
}

void CompactionRoutePipeline::NotifyHelpers() noexcept {
    // Work is already accepted: never report a callback failure as a failed
    // Submit, which would let callers undo its live memory/lifetime charges.
    if (helper_wakeup_) helper_wakeup_();
}

void CompactionRoutePipeline::Wait(const BatchHandle& batch) {
    if (batch == nullptr) return;
    std::unique_lock<std::mutex> lock(batch->mutex);
    batch->completed.wait(lock, [&batch] { return batch->outstanding == 0; });
    if (batch->first_error) std::rethrow_exception(batch->first_error);
}

void CompactionRoutePipeline::RunCooperatively(
    size_t task_count, const std::function<void(size_t)>& task) {
    if (current_route_worker != this || !task)
        throw std::logic_error("cooperative route work needs its owning worker");
    if (task_count == 0) return;
    if (task_count == 1) {
        task(0);
        return;
    }
    if (current_route_helper) {
        // Current production children are leaves. Preserve nested API use
        // without lending a range worker to another queued fork/join: drain
        // every nested ordinal serially, then propagate its first exception.
        std::exception_ptr error;
        for (size_t ordinal = 0; ordinal < task_count; ++ordinal) {
            try { task(ordinal); }
            catch (...) { if (!error) error = std::current_exception(); }
        }
        if (error) std::rethrow_exception(error);
        return;
    }
    // Execute retains this captured batch through its complete task. A
    // callback may have installed an unrelated ambient retry scope: children
    // and dispatch failures still belong to the captured invocation, including
    // an ownerless invocation. Restore that ambient scope after the full join.
    IoRetryContext* const owner = current_route_batch->retry_context;
    IoRetryScope retry_scope(owner, current_route_batch->retry_job);
    BatchHandle batch;
    std::exception_ptr error;
    try {
        batch = CreateBatch();
        for (size_t ordinal = 0; ordinal < task_count; ++ordinal)
            SubmitImpl(batch, [&task, ordinal] { task(ordinal); }, true);
    } catch (const std::bad_alloc&) {
        // SubmitImpl releases its locks before this boundary and increments
        // outstanding only after enqueue succeeds. Wake accepted retries with
        // the initiating cause BEFORE draining; their buffers still require
        // the complete join below. Child callback errors are handled later.
        try { FailIoTerminal(ENOMEM, "compaction-route-child-dispatch", owner); }
        catch (...) { error = std::current_exception(); }
    } catch (...) {
        error = std::current_exception();
    }
    for (;;) {
        WorkItem item;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            const auto selected = std::find_if(
                queue_.begin(), queue_.end(), [&](const WorkItem& candidate) {
                    return candidate.batch == batch;
                });
            if (selected == queue_.end()) break;
            item = std::move(*selected);
            queue_.erase(selected);
            ++batch->active;
            queued_.fetch_sub(1, std::memory_order_relaxed);
            if (!item.helper_eligible ||
                helper_queued_.fetch_sub(1, std::memory_order_relaxed) == 0)
                std::abort();
        }
        const uint64_t queue_wait_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - item.submitted).count());
        queue_wait_ns_.fetch_add(queue_wait_ns, std::memory_order_relaxed);
        UpdateMax(max_queue_wait_ns_, queue_wait_ns);
        std::exception_ptr child_error;
        try {
            item.task();
        } catch (...) {
            child_error = std::current_exception();
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (batch->active == 0) std::abort();
            --batch->active;
        }
        // This is still the same physical worker: its parent accounts CPU,
        // wall time and active-worker occupancy. Count the child completion,
        // but never double-count a worker or its CPU time.
        completed_.fetch_add(1, std::memory_order_relaxed);
        Complete(batch, child_error);
    }
    try {
        Wait(batch);
    } catch (...) {
        if (!error) error = std::current_exception();
    }
    if (error) std::rethrow_exception(error);
}

void CompactionRoutePipeline::AccountScratchWrite(uint64_t bytes) noexcept {
    const uint64_t written = scratch_write_bytes_.fetch_add(
        bytes, std::memory_order_relaxed);
    const uint64_t prior = scratch_live_bytes_.fetch_add(
        bytes, std::memory_order_relaxed);
    if (written > UINT64_MAX - bytes || prior > UINT64_MAX - bytes)
        std::abort();
    UpdateMax(scratch_peak_bytes_, prior + bytes);
}

void CompactionRoutePipeline::AccountScratchRead(uint64_t bytes) noexcept {
    const uint64_t prior = scratch_read_bytes_.fetch_add(
        bytes, std::memory_order_relaxed);
    if (prior > UINT64_MAX - bytes) std::abort();
}

void CompactionRoutePipeline::AccountScratchUnlink(uint64_t bytes) noexcept {
    const uint64_t prior = scratch_live_bytes_.fetch_sub(
        bytes, std::memory_order_relaxed);
    if (prior < bytes) std::abort();
}

void CompactionRoutePipeline::AccountRouteMemory(
    uint64_t scratch_bytes, uint64_t map_debt_bytes,
    uint64_t map_transient_bytes) noexcept {
    std::lock_guard<std::mutex> lock(route_memory_mutex_);
    auto add = [](uint64_t& target, uint64_t value) {
        if (target > UINT64_MAX - value) std::abort();
        target += value;
    };
    add(route_memory_.scratch_reserved_live_bytes, scratch_bytes);
    add(route_memory_.map_debt_reserved_live_bytes, map_debt_bytes);
    add(route_memory_.map_transient_reserved_live_bytes,
        map_transient_bytes);
    route_memory_.scratch_reserved_peak_bytes = std::max(
        route_memory_.scratch_reserved_peak_bytes,
        route_memory_.scratch_reserved_live_bytes);
    route_memory_.map_debt_reserved_peak_bytes = std::max(
        route_memory_.map_debt_reserved_peak_bytes,
        route_memory_.map_debt_reserved_live_bytes);
    route_memory_.map_transient_reserved_peak_bytes = std::max(
        route_memory_.map_transient_reserved_peak_bytes,
        route_memory_.map_transient_reserved_live_bytes);
    if (route_memory_.scratch_reserved_live_bytes >
            UINT64_MAX - route_memory_.map_debt_reserved_live_bytes ||
        route_memory_.scratch_reserved_live_bytes +
                route_memory_.map_debt_reserved_live_bytes >
            UINT64_MAX - route_memory_.map_transient_reserved_live_bytes) {
        std::abort();
    }
    route_memory_.gate_reserved_live_bytes =
        route_memory_.scratch_reserved_live_bytes +
        route_memory_.map_debt_reserved_live_bytes +
        route_memory_.map_transient_reserved_live_bytes;
    route_memory_.gate_reserved_peak_bytes = std::max(
        route_memory_.gate_reserved_peak_bytes,
        route_memory_.gate_reserved_live_bytes);
    if (route_memory_.sequence == UINT64_MAX) std::abort();
    ++route_memory_.sequence;
}

void CompactionRoutePipeline::ReleaseRouteMemory(
    uint64_t scratch_bytes, uint64_t map_debt_bytes,
    uint64_t map_transient_bytes) noexcept {
    std::lock_guard<std::mutex> lock(route_memory_mutex_);
    if (route_memory_.scratch_reserved_live_bytes < scratch_bytes ||
        route_memory_.map_debt_reserved_live_bytes < map_debt_bytes ||
        route_memory_.map_transient_reserved_live_bytes <
            map_transient_bytes) {
        std::abort();
    }
    route_memory_.scratch_reserved_live_bytes -= scratch_bytes;
    route_memory_.map_debt_reserved_live_bytes -= map_debt_bytes;
    route_memory_.map_transient_reserved_live_bytes -=
        map_transient_bytes;
    route_memory_.gate_reserved_live_bytes =
        route_memory_.scratch_reserved_live_bytes +
        route_memory_.map_debt_reserved_live_bytes +
        route_memory_.map_transient_reserved_live_bytes;
    if (route_memory_.sequence == UINT64_MAX) std::abort();
    ++route_memory_.sequence;
}

CompactionRoutePipeline::RouteMemoryStats
CompactionRoutePipeline::GetRouteMemoryStats() const noexcept {
    std::lock_guard<std::mutex> lock(route_memory_mutex_);
    return route_memory_;
}

CompactionRoutePipeline::Stats
CompactionRoutePipeline::GetStats() const noexcept {
    return {
        static_cast<uint64_t>(workers_.size()),
        submitted_.load(std::memory_order_relaxed),
        completed_.load(std::memory_order_relaxed),
        active_.load(std::memory_order_relaxed),
        peak_active_.load(std::memory_order_relaxed),
        peak_queued_.load(std::memory_order_relaxed),
        queue_wait_ns_.load(std::memory_order_relaxed),
        max_queue_wait_ns_.load(std::memory_order_relaxed),
        worker_wall_ns_.load(std::memory_order_relaxed),
        worker_cpu_ns_.load(std::memory_order_relaxed),
        scratch_live_bytes_.load(std::memory_order_relaxed),
        scratch_peak_bytes_.load(std::memory_order_relaxed),
        scratch_write_bytes_.load(std::memory_order_relaxed),
        scratch_read_bytes_.load(std::memory_order_relaxed),
        helper_tasks_.load(std::memory_order_relaxed),
        helper_active_.load(std::memory_order_relaxed),
        helper_peak_active_.load(std::memory_order_relaxed),
    };
}

CompactionRoutePipeline::WorkItem
CompactionRoutePipeline::TakeWorkLocked(bool helper_only) {
    // Preserve least-active scheduling, restricted to independent children
    // for borrowed range workers. Ties retain original queue order.
    auto selected = queue_.end();
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
        if (helper_only && !it->helper_eligible) continue;
        if (selected == queue_.end() || it->batch->active < selected->batch->active)
            selected = it;
    }
    if (selected == queue_.end()) {
        if (!helper_only) std::abort();
        return {};
    }
    WorkItem item = std::move(*selected);
    queue_.erase(selected);
    ++item.batch->active;
    queued_.fetch_sub(1, std::memory_order_relaxed);
    if (item.helper_eligible &&
        helper_queued_.fetch_sub(1, std::memory_order_relaxed) == 0)
        std::abort();
    return item;
}

bool CompactionRoutePipeline::TryExecuteOne() {
    // Helping never adds another wait stack to an active route parent.
    if (current_route_worker != nullptr) return false;
    WorkItem item;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stopping_ || queue_.empty()) return false;
        item = TakeWorkLocked(true);
        if (!item.task) return false;
    }
    Execute(item, true);
    return true;
}

void CompactionRoutePipeline::WorkerMain() {
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), "axiom-route");
#endif
    NameCurrentThreadStack();
    for (;;) {
        WorkItem item;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            available_.wait(lock, [this] {
                return stopping_ || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stopping_) return;
                continue;
            }
            item = TakeWorkLocked();
        }
        Execute(item, false);
    }
}

void CompactionRoutePipeline::Execute(const WorkItem& item, bool helper) {
    IoRetryScope retry_scope(item.batch->retry_context, item.batch->retry_job);
    // Borrowed children own one physical CPU/wall/occupancy interval. Nested
    // cooperative calls, if any, remain serial inside that same interval.
    RouteWorkerScope worker_scope(this, helper, item.batch.get());
    const auto work_begin = std::chrono::steady_clock::now();
    const uint64_t queue_wait_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            work_begin - item.submitted).count());
    queue_wait_ns_.fetch_add(queue_wait_ns, std::memory_order_relaxed);
    UpdateMax(max_queue_wait_ns_, queue_wait_ns);

    std::exception_ptr error;
    const uint64_t active =
        active_.fetch_add(1, std::memory_order_relaxed) + 1;
    UpdateMax(peak_active_, active);
    if (helper) {
        helper_tasks_.fetch_add(1, std::memory_order_relaxed);
        const uint64_t helpers =
            helper_active_.fetch_add(1, std::memory_order_relaxed) + 1;
        UpdateMax(helper_peak_active_, helpers);
    }
    const uint64_t cpu_begin = ThreadCpuNs();
    try {
        item.task();
    } catch (...) {
        error = std::current_exception();
    }
    const uint64_t cpu_end = ThreadCpuNs();
    const uint64_t worker_wall_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - work_begin).count());
    worker_wall_ns_.fetch_add(worker_wall_ns, std::memory_order_relaxed);
    if (cpu_end >= cpu_begin) {
        worker_cpu_ns_.fetch_add(
            cpu_end - cpu_begin, std::memory_order_relaxed);
    }
    if (helper &&
        helper_active_.fetch_sub(1, std::memory_order_relaxed) == 0)
        std::abort();
    const uint64_t prior = active_.fetch_sub(1, std::memory_order_relaxed);
    if (prior == 0) std::abort();
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (item.batch->active == 0) std::abort();
        --item.batch->active;
    }
    // Same batch and exactly the same final completion as a dedicated worker:
    // successors submitted by item.task() are already outstanding here.
    completed_.fetch_add(1, std::memory_order_relaxed);
    Complete(item.batch, error);
}

void CompactionRoutePipeline::Complete(const BatchHandle& batch,
                                       std::exception_ptr error) {
    std::lock_guard<std::mutex> lock(batch->mutex);
    if (error && !batch->first_error) batch->first_error = error;
    if (batch->outstanding == 0) std::abort();
    if (--batch->outstanding == 0) batch->completed.notify_all();
}

}  // namespace axiom
