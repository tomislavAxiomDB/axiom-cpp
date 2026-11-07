#include "compaction_read_pipeline.h"
#include "storage_io.h"

#include "io_account.h"
#include "io_retry.h"
#include "optional_compaction_io.h"
#include "vma_name.h"

#include <liburing.h>
#include <pthread.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace axiom {

struct CompactionReadPipeline::State {
    struct Request {
        Token token = 0;
        int fd = -1;
        void* buffer = nullptr;
        size_t bytes = 0;
        off_t offset = 0;
        size_t done_bytes = 0;
        size_t slot = 0;
        IoRetryContext* completion_owner = nullptr;
        std::unique_ptr<IoScope> accounting;
        OptionalCompactionIo::Permit optional_permit;
        ssize_t result = -1;
        bool complete = false;
        std::condition_variable completion;
    };

    // One descriptor per existing active-request slot, allocated once. Public
    // tokens identify logical reads; a slot generation identifies exactly one
    // physical SQE, including each continuation of a pool extent read.
    struct Operation {
        std::shared_ptr<Request> request;
        uint64_t next_identity = 0;
        uint64_t outstanding_identity = 0;
        size_t submitted_bytes = 0;
    };

    explicit State(size_t requested_capacity, DiagnosticContext context)
        : diagnostics(context), capacity(std::max<size_t>(1, requested_capacity)),
          operations(capacity) {
        free_slots.reserve(capacity);
        for (size_t slot = 0; slot < capacity; ++slot) {
            operations[slot].next_identity = capacity + slot;
            free_slots.push_back(capacity - slot - 1);
        }
        const unsigned entries = static_cast<unsigned>(
            std::min<size_t>(capacity, static_cast<size_t>(UINT_MAX)));
        if (io_uring_queue_init(std::max(2u, entries), &ring, 0) != 0)
            return;
        wake_fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (wake_fd < 0) {
            const int error = errno;
            io_uring_queue_exit(&ring);
            throw std::system_error(error, std::system_category(),
                                    "compaction read eventfd");
        }
        ring_ok = true;
        try {
            worker = std::thread(&State::WorkerMain, this);
        } catch (...) {
            ::close(wake_fd);
            io_uring_queue_exit(&ring);
            ring_ok = false;
            throw;
        }
    }

    ~State() {
        if (!ring_ok) return;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            SignalWork();
        }
        capacity_available.notify_all();
        if (worker.joinable()) worker.join();
        ::close(wake_fd);
        io_uring_queue_exit(&ring);
    }

    void SignalWork() noexcept {
        const uint64_t one = 1;
        ssize_t result;
        do { result = ::write(wake_fd, &one, sizeof(one)); }
        while (result < 0 && errno == EINTR);
        // A saturated eventfd is already readable: the wake is not lost.
        if (result != sizeof(one) && !(result < 0 && errno == EAGAIN))
            std::abort();
    }

    void DrainWorkSignal() noexcept {
        uint64_t wakes;
        ssize_t result;
        do { result = ::read(wake_fd, &wakes, sizeof(wakes)); }
        while (result < 0 && errno == EINTR);
        if (result != sizeof(wakes) && !(result < 0 && errno == EAGAIN))
            std::abort();
    }

    void WorkerMain() {
#if defined(__linux__)
        (void)pthread_setname_np(pthread_self(), "axiom-cmp-io");
#endif
        NameCurrentThreadStack();
        DiagnosticScope diagnostic_scope(diagnostics.context());
        // Transport recovery cannot throw a database's terminal-close signal
        // while this owner still borrows accepted read buffers. Data-file
        // retries and terminal error reporting stay with SortedRunReader.
        IoRetryScope retry_scope(nullptr);
        for (;;) {
            // Release completed scheduler credits before issuing more reads.
            // Bound harvesting so a stream of CQEs cannot starve submissions.
            for (size_t done = 0; done < capacity && HarvestOne(); ++done) {}
            std::shared_ptr<Request> request;
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (pending.empty() || kernel_inflight == capacity) {
                    lock.unlock();
                    // Drain BEFORE the final queue check. A publication before
                    // this read is found below; one after it leaves a readable
                    // eventfd even if it races the transition into poll().
                    DrainWorkSignal();
                    lock.lock();
                }
                if ((stopping || transport_error.load(std::memory_order_acquire) != 0) &&
                    pending.empty() && kernel_inflight == 0)
                    return;
                if (!pending.empty() &&
                    (kernel_inflight < capacity || transport_error.load(std::memory_order_acquire) != 0)) {
                    request = std::move(pending.front());
                    pending.pop_front();
                } else waiting_for_events = true;
            }
            if (request) {
                SubmitKernel(request);
                continue;
            }
            // A CQE-only wait ignores newly queued reads until an unrelated
            // old read completes. Both sources of progress must wake this one
            // ring owner; no additional requests, threads, or buffers exist.
            pollfd descriptors[2]{{ring.ring_fd, POLLIN, 0},
                                  {wake_fd, POLLIN, 0}};
            int ready;
            do { ready = ::poll(descriptors, 2, -1); }
            while (ready < 0 && errno == EINTR);
            const int poll_error = ready < 0 ? (errno ? errno : EIO) : EIO;
            {
                std::lock_guard<std::mutex> lock(mutex);
                waiting_for_events = false;
            }
            // Bad owned descriptors are lifetime bugs. Environmental poll
            // failures disable admission, then keep harvesting real CQEs.
            if (((descriptors[0].revents | descriptors[1].revents) & POLLNVAL) != 0 ||
                (descriptors[1].revents & (POLLERR | POLLHUP)) != 0 ||
                (ready < 0 && IoErrnoIsBug(poll_error)))
                std::abort();
            if (ready <= 0 || (descriptors[0].revents & (POLLERR | POLLHUP)) != 0) {
                Degrade(poll_error);
                RetryCompletionTransport(poll_error);
            }
        }
    }

    int Degrade(int error) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            int expected = 0;
            transport_error.compare_exchange_strong(expected, error, std::memory_order_acq_rel);
        }
        capacity_available.notify_all();
        return transport_error.load(std::memory_order_acquire);
    }

    void InvalidCompletion(uint64_t identity, ssize_t result) {
        bool abort_policy = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            completion_error.store(EILSEQ, std::memory_order_release);
            ++invalid_completions;
            // The slot pins each active request while Wait is excluded. The
            // explicit owner cannot expire until Wait returns. BeginFailure
            // takes only the context mutex and invokes no callback; no context
            // mutex-held path enters this pipeline. Completed tokens have no
            // slot/owner and are deliberately excluded from this publication.
            for (const auto& operation : operations) {
                if (!operation.request) continue;
                if (auto* owner = operation.request->completion_owner) {
                    owner->BeginFailure(EILSEQ);
                    abort_policy |= owner->abort_on_invariant_violation();
                }
            }
        }
        capacity_available.notify_all();
        // Never retain a borrowed owner's diagnostic context after unlocking:
        // another thread may finish Wait and destroy that owner immediately.
        diagnostics.Log(LogLevel::Error, "invariant", [&](std::ostream& log) {
            log << "[compaction-read-completion] invariant violation: physical identity="
                << identity << " result=" << result
                << "; retaining genuine outstanding reads; reopen required\n";
        });
        if (abort_policy) std::abort();
    }

    void RetryCompletionTransport(int error) {
        bool owned;
        { std::lock_guard<std::mutex> lock(mutex); owned = kernel_inflight != 0; }
        // Without accepted I/O the worker can finish its pending requests and
        // stop immediately. Otherwise retain ownership while the existing
        // environmental retry policy gives the completion transport time.
        if (owned) IoRetryBackoff("compaction-read-completion", error, ++transport_retries);
    }

    void SubmitKernel(const std::shared_ptr<Request>& request) {
        if (completion_error.load(std::memory_order_acquire)) {
            Finish(request, -EILSEQ);
            return;
        }
        if (operation_exhausted.load(std::memory_order_acquire)) {
            Finish(request, -EOVERFLOW);
            return;
        }
        if (const int failure = transport_error.load(std::memory_order_acquire)) {
            Finish(request, -failure);
            return;
        }
        storage::ReadExtent extent;
        for (;;) {
            if (!storage::MapRead(request->fd, request->offset + request->done_bytes,
                                  request->bytes - request->done_bytes, extent)) {
                Finish(request, -errno);
                return;
            }
            if (!extent.bytes || !extent.zero) break;
            std::memset(static_cast<char*>(request->buffer) + request->done_bytes, 0, extent.bytes);
            request->done_bytes += extent.bytes;
        }
        if (!extent.bytes) {
            Finish(request, static_cast<ssize_t>(request->done_bytes));
            return;
        }
        uint64_t identity;
        bool exhausted;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& operation = operations[request->slot];
            identity = operation.next_identity;
            if (!identity || operation.outstanding_identity || operation.request != request)
                std::abort(); // corrupted descriptor ownership is not a stale CQE
            operation.next_identity = identity > UINT64_MAX - capacity ? 0 : identity + capacity;
            exhausted = operation.next_identity == 0;
            if (exhausted) {
                operation_exhausted.store(true, std::memory_order_release);
                admission_error.store(EOVERFLOW, std::memory_order_release);
            }
            operation.submitted_bytes = extent.bytes;
            operation.outstanding_identity = identity;
        }
        if (exhausted) capacity_available.notify_all();
        io_uring_sqe* sqe = io_uring_get_sqe(&ring);
        if (sqe == nullptr) {
            // Every earlier SQE is submitted immediately and accepted depth
            // never exceeds the ring size. This is an internal shape violation.
            std::abort();
        }
        io_uring_prep_read(sqe, extent.fd,
                           static_cast<char*>(request->buffer) + request->done_bytes,
                           static_cast<unsigned>(extent.bytes), extent.offset);
        io_uring_sqe_set_data64(sqe, identity);
        int submit_result;
        do {
            submit_result = io_uring_submit(&ring);
        } while (submit_result == -EINTR);
        if (submit_result != 1) {
            if (submit_result > 1 || (submit_result < 0 && IoErrnoIsBug(-submit_result)))
                std::abort();
            // This ordinary (non-SQPOLL) ring submits one SQE at a time. A
            // nonpositive result accepted none of THIS request; earlier reads
            // remain owned and no subsequent call may submit the pending SQE.
            const int failure = Degrade(submit_result < 0 ? -submit_result : EIO);
            {
                std::lock_guard<std::mutex> lock(mutex);
                operations[request->slot].outstanding_identity = 0;
            }
            Finish(request, -failure);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++kernel_inflight;
            peak_kernel_inflight = std::max(peak_kernel_inflight,
                                            kernel_inflight);
        }
    }

    bool HarvestOne() {
        io_uring_cqe* cqe = nullptr;
        int rc;
        do {
            rc = io_uring_peek_cqe(&ring, &cqe);
        } while (rc == -EINTR);
        if (rc == -EAGAIN) return false;
        if (rc < 0) {
            if (IoErrnoIsBug(-rc)) std::abort();
            Degrade(-rc);
            RetryCompletionTransport(-rc);
            return false;
        }
        if (cqe == nullptr) std::abort();

        const uint64_t identity = io_uring_cqe_get_data64(cqe);
        const ssize_t result = cqe->res;
        io_uring_cqe_seen(&ring, cqe);

        std::shared_ptr<Request> request;
        size_t submitted_bytes = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& operation = operations[identity % capacity];
            if (identity != 0 && operation.outstanding_identity == identity &&
                operation.request && kernel_inflight != 0) {
                request = operation.request;
                submitted_bytes = operation.submitted_bytes;
                operation.outstanding_identity = 0;
                --kernel_inflight;
            }
        }

        if (!request) {
            // An extra stale/foreign CQE proves no caller buffer has drained.
            // Consume it without changing any genuine operation's ownership.
            InvalidCompletion(identity, result);
            return true;
        }
        if (result > 0 && static_cast<size_t>(result) > submitted_bytes)
            InvalidCompletion(identity, result);
        if (completion_error.load(std::memory_order_acquire)) {
            Finish(request, -EILSEQ);
            return true;
        }

        if (result > 0) request->done_bytes += static_cast<size_t>(result);
        if (result > 0 && size_t(result) == submitted_bytes &&
            request->done_bytes < request->bytes) {
            // Same logical token/credit, fresh physical identity. An old
            // continuation CQE can never retire this next SQE's borrower.
            SubmitKernel(request);
            return true;
        }
        Finish(request, result < 0 ? result : static_cast<ssize_t>(request->done_bytes));
        return true;
    }

    void Finish(const std::shared_ptr<Request>& request, ssize_t result) {

        // A scheduler slot describes a kernel operation, not the time until a
        // cursor next asks for its data. Settle at CQE harvest before making
        // completion visible to Wait().
        request->accounting->Settle(result);
        request->accounting.reset();
        request->optional_permit.Reset();

        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& operation = operations[request->slot];
            if (operation.request != request || operation.outstanding_identity)
                std::abort(); // Finish never releases an accepted kernel read
            if (completion_error.load(std::memory_order_acquire)) result = -EILSEQ;
            request->result = result;
            request->completion_owner = nullptr;
            operation.request.reset();
            free_slots.push_back(request->slot); // preallocated at construction
            request->complete = true;
            if (active == 0) std::abort();
            --active;
            ++completed;
        }
        request->completion.notify_all();
        capacity_available.notify_one();
    }

    // Immutable before worker start; standalone services own a stderr sink,
    // while database-owned services join before their borrowed context dies.
    DiagnosticOwner diagnostics;
    const size_t capacity;
    io_uring ring{};
    int wake_fd = -1;
    bool ring_ok = false;
    std::atomic<int> transport_error{0};
    std::atomic<int> admission_error{0};
    std::atomic<int> completion_error{0};
    std::atomic<bool> operation_exhausted{false};
    uint64_t transport_retries = 0;
    mutable std::mutex mutex;
    std::condition_variable capacity_available;
    std::deque<std::shared_ptr<Request>> pending;
    std::unordered_map<Token, std::shared_ptr<Request>> requests;
    std::vector<Operation> operations;
    std::vector<size_t> free_slots;
    bool stopping = false;
    bool waiting_for_events = false;
    Token next_token = 1;
    size_t admission_waiters = 0;
    size_t completion_waiters = 0;
    size_t active = 0;
    size_t kernel_inflight = 0;
    size_t peak_kernel_inflight = 0;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t invalid_completions = 0;
    std::thread worker;
};

CompactionReadPipeline::CompactionReadPipeline(size_t max_inflight, DiagnosticContext diagnostics)
    : state_(std::make_unique<State>(max_inflight, diagnostics)) {
}

CompactionReadPipeline::~CompactionReadPipeline() = default;

bool CompactionReadPipeline::available() const noexcept {
    return state_ != nullptr && state_->ring_ok &&
           state_->transport_error.load(std::memory_order_acquire) == 0 &&
           state_->admission_error.load(std::memory_order_acquire) == 0 &&
           state_->completion_error.load(std::memory_order_acquire) == 0;
}

CompactionReadPipeline::Token CompactionReadPipeline::Submit(
    int fd, void* buffer, size_t bytes, off_t offset, OptionalCompactionIo* optional_io,
    IoRetryContext* invocation_owner, size_t max_transfer_bytes) {
    return SubmitImpl(fd, buffer, bytes, offset, optional_io, invocation_owner, nullptr, max_transfer_bytes);
}

CompactionReadPipeline::Token CompactionReadPipeline::SubmitOwned(
    int fd, void* buffer, size_t bytes, off_t offset, IoRetryContext* completion_owner,
    OptionalCompactionIo* optional_io, size_t max_transfer_bytes) {
    return SubmitImpl(fd, buffer, bytes, offset, optional_io, completion_owner, completion_owner, max_transfer_bytes);
}

CompactionReadPipeline::Token CompactionReadPipeline::SubmitImpl(
    int fd, void* buffer, size_t bytes, off_t offset, OptionalCompactionIo* optional_io,
    IoRetryContext* invocation_owner, IoRetryContext* completion_owner, size_t max_transfer_bytes) {
    if (state_ && state_->completion_error.load(std::memory_order_acquire)) {
        DiagnosticScope diagnostics(state_->diagnostics.context());
        FailInvariant("compaction-read-completion-admission", invocation_owner);
    }
    if (!available() || fd < 0 || buffer == nullptr || bytes == 0 ||
        bytes > UINT_MAX)
        return 0;

    auto request = std::make_shared<State::Request>();
    request->fd = fd;
    request->buffer = buffer;
    request->bytes = bytes;
    request->offset = offset;
    request->completion_owner = completion_owner;
    // Before reserving shared request capacity: a throttled optional producer
    // cannot occupy the queue slots needed by unrelated required compaction.
    if (optional_io) request->optional_permit = optional_io->Acquire(bytes);
    {
        std::unique_lock<std::mutex> lock(state_->mutex);
        const auto ready = [this] {
            return state_->stopping || state_->transport_error.load(std::memory_order_acquire) != 0 ||
                   state_->admission_error.load(std::memory_order_acquire) != 0 ||
                   state_->completion_error.load(std::memory_order_acquire) != 0 ||
                   state_->active < state_->capacity;
        };
        if (!ready()) {
            struct Waiter {
                State& state;
                explicit Waiter(State& value) : state(value) { ++state.admission_waiters; }
                ~Waiter() { --state.admission_waiters; }
            } waiter(*state_);
            state_->capacity_available.wait(lock, ready);
        }
        if (state_->completion_error.load(std::memory_order_acquire)) {
            lock.unlock();
            DiagnosticScope diagnostics(state_->diagnostics.context());
            FailInvariant("compaction-read-completion-admission", invocation_owner);
        }
        if (state_->stopping || state_->transport_error.load(std::memory_order_acquire) != 0 ||
            state_->admission_error.load(std::memory_order_acquire) != 0) return 0;
        // Zero permanently denotes an exhausted namespace, never a request.
        // A refusal must precede scheduler admission and buffer publication.
        if (state_->next_token == 0) {
            state_->admission_error.store(EOVERFLOW, std::memory_order_release);
            lock.unlock();
            state_->capacity_available.notify_all();
            return 0;
        }
        request->token = state_->next_token;
        if (!state_->requests.emplace(request->token, request).second) {
            // This is inconsistent ownership, not ordinary namespace
            // exhaustion. Preserve the existing request and publish the
            // initiating owner failure before any caller-side sibling drain.
            state_->admission_error.store(EILSEQ, std::memory_order_release);
            lock.unlock();
            state_->capacity_available.notify_all();
            DiagnosticScope diagnostics(state_->diagnostics.context());
            FailInvariant("compaction-read-token-collision", invocation_owner);
        }
        state_->next_token = request->token == std::numeric_limits<Token>::max()
            ? 0 : request->token + 1;
        if (state_->free_slots.empty()) std::abort();
        request->slot = state_->free_slots.back();
        state_->free_slots.pop_back();
        state_->operations[request->slot].request = request;
        ++state_->active;
        if (state_->next_token == 0) {
            // Wake capacity waiters now, even when the final request is still
            // waiting for its scheduler credit. This admission-only refusal
            // never participates in the worker's transport/drain decisions.
            state_->admission_error.store(EOVERFLOW, std::memory_order_release);
            state_->capacity_available.notify_all();
        }
    }

    try {
        // Admission remains on the submitting range worker. Up to the bounded
        // range-worker count can therefore expose real compact-read pressure
        // to IoScheduler, while the independent completion thread can always
        // reap prior CQEs and return their slots.
        request->accounting = std::make_unique<IoScope>(
            IoAccount::kCompactRead, bytes, 1, max_transfer_bytes);
        int failure;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            failure = state_->completion_error.load(std::memory_order_acquire);
            if (!failure) failure = state_->transport_error.load(std::memory_order_acquire);
            if (!failure) {
                const bool wake = state_->pending.empty();
                state_->pending.push_back(request);
                // Coalesce wake syscalls while queued work is already visible.
                if (wake) state_->SignalWork();
            }
            ++state_->submitted;
        }
        // Admission may have blocked while the ring owner drained and exited.
        // This token was never queued/accepted, so its submitting owner can
        // settle its grant directly instead of enqueueing to a dead worker.
        if (failure) state_->Finish(request, -failure);
    } catch (...) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->requests.erase(request->token);
        request->completion_owner = nullptr;
        state_->operations[request->slot].request.reset();
        state_->free_slots.push_back(request->slot);
        if (state_->active == 0) std::abort();
        --state_->active;
        state_->capacity_available.notify_one();
        throw;
    }
    return request->token;
}

ssize_t CompactionReadPipeline::Wait(Token token) {
    if (state_ == nullptr || !state_->ring_ok || token == 0) return -1;
    std::unique_lock<std::mutex> lock(state_->mutex);
    const auto it = state_->requests.find(token);
    if (it == state_->requests.end()) return -1;
    const std::shared_ptr<State::Request> request = it->second;
    if (!request->complete) {
        struct Waiting {
            State& state;
            explicit Waiting(State& value) : state(value) { ++state.completion_waiters; }
            ~Waiting() { --state.completion_waiters; }
        } waiting(*state_);
        request->completion.wait(lock, [&request] { return request->complete; });
    }
    const ssize_t result = request->result;
    state_->requests.erase(token);
    return result;
}

CompactionReadPipeline::Stats CompactionReadPipeline::GetStats() const {
    Stats stats;
    if (state_ == nullptr) return stats;
    std::lock_guard<std::mutex> lock(state_->mutex);
    stats.capacity = state_->capacity;
    stats.active = state_->active;
    stats.kernel_inflight = state_->kernel_inflight;
    stats.peak_kernel_inflight = state_->peak_kernel_inflight;
    stats.submitted = state_->submitted;
    stats.completed = state_->completed;
    stats.transport_error = state_->transport_error.load(std::memory_order_acquire);
    stats.admission_error = state_->admission_error.load(std::memory_order_acquire);
    stats.completion_error = state_->completion_error.load(std::memory_order_acquire);
    stats.invalid_completions = state_->invalid_completions;
    stats.admission_waiters = state_->admission_waiters;
    stats.completion_waiters = state_->completion_waiters;
    stats.waiting_for_events = state_->waiting_for_events;
    return stats;
}

void CompactionReadPipeline::SetNextTokenForTesting(Token token) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->next_token = token;
}

void CompactionReadPipeline::SetNextOperationForTesting(size_t slot, uint64_t identity) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (slot >= state_->capacity || state_->operations[slot].request ||
        identity == 0 || identity % state_->capacity != slot) std::abort();
    state_->operations[slot].next_identity = identity;
}

}  // namespace axiom
