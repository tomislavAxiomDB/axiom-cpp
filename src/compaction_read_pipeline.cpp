#include "compaction_read_pipeline.h"
#include "storage_io.h"

#include "io_account.h"
#include "optional_compaction_io.h"
#include "vma_name.h"

#include <liburing.h>
#include <pthread.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

namespace axiom {

struct CompactionReadPipeline::State {
    struct Request {
        Token token = 0;
        int fd = -1;
        void* buffer = nullptr;
        size_t bytes = 0;
        off_t offset = 0;
        size_t done_bytes = 0;
        size_t submitted_bytes = 0;
        std::unique_ptr<IoScope> accounting;
        OptionalCompactionIo::Permit optional_permit;
        ssize_t result = -1;
        bool complete = false;
        std::condition_variable completion;
    };

    explicit State(size_t requested_capacity)
        : capacity(std::max<size_t>(1, requested_capacity)) {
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
                if (stopping && pending.empty() && kernel_inflight == 0)
                    return;
                if (!pending.empty() && kernel_inflight < capacity) {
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
            if (ready <= 0 ||
                ((descriptors[0].revents | descriptors[1].revents) &
                 (POLLERR | POLLHUP | POLLNVAL)) != 0)
                std::abort();
            std::lock_guard<std::mutex> lock(mutex);
            waiting_for_events = false;
        }
    }

    void SubmitKernel(const std::shared_ptr<Request>& request) {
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
        request->submitted_bytes = extent.bytes;
        io_uring_sqe* sqe = io_uring_get_sqe(&ring);
        if (sqe == nullptr) {
            // Every earlier SQE is submitted immediately and accepted depth
            // never exceeds the ring size. This is an internal shape violation.
            std::abort();
        }
        io_uring_prep_read(sqe, extent.fd,
                           static_cast<char*>(request->buffer) + request->done_bytes,
                           static_cast<unsigned>(extent.bytes), extent.offset);
        io_uring_sqe_set_data64(sqe, request->token);
        int submit_result;
        do {
            submit_result = io_uring_submit(&ring);
        } while (submit_result == -EINTR);
        if (submit_result != 1) std::abort();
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
        if (rc < 0 || cqe == nullptr) std::abort();

        const Token token = io_uring_cqe_get_data64(cqe);
        const ssize_t result = cqe->res;
        io_uring_cqe_seen(&ring, cqe);

        std::shared_ptr<Request> request;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto it = requests.find(token);
            if (it == requests.end() || kernel_inflight == 0) std::abort();
            request = it->second;
            --kernel_inflight;
        }

        if (result > 0) request->done_bytes += static_cast<size_t>(result);
        if (result > 0 && size_t(result) == request->submitted_bytes &&
            request->done_bytes < request->bytes) {
            // Continue on the SAME token/accounting credit. No worker waits
            // here and other cursors retain their existing ring concurrency.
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
            request->result = result;
            request->complete = true;
            if (active == 0) std::abort();
            --active;
            ++completed;
        }
        request->completion.notify_all();
        capacity_available.notify_one();
    }

    const size_t capacity;
    io_uring ring{};
    int wake_fd = -1;
    bool ring_ok = false;
    mutable std::mutex mutex;
    std::condition_variable capacity_available;
    std::deque<std::shared_ptr<Request>> pending;
    std::unordered_map<Token, std::shared_ptr<Request>> requests;
    bool stopping = false;
    bool waiting_for_events = false;
    Token next_token = 1;
    size_t active = 0;
    size_t kernel_inflight = 0;
    size_t peak_kernel_inflight = 0;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    std::thread worker;
};

CompactionReadPipeline::CompactionReadPipeline(size_t max_inflight)
    : state_(std::make_unique<State>(max_inflight)) {
}

CompactionReadPipeline::~CompactionReadPipeline() = default;

bool CompactionReadPipeline::available() const noexcept {
    return state_ != nullptr && state_->ring_ok;
}

CompactionReadPipeline::Token CompactionReadPipeline::Submit(
    int fd, void* buffer, size_t bytes, off_t offset, OptionalCompactionIo* optional_io) {
    if (!available() || fd < 0 || buffer == nullptr || bytes == 0 ||
        bytes > UINT_MAX)
        return 0;

    auto request = std::make_shared<State::Request>();
    request->fd = fd;
    request->buffer = buffer;
    request->bytes = bytes;
    request->offset = offset;
    // Before reserving shared request capacity: a throttled optional producer
    // cannot occupy the queue slots needed by unrelated required compaction.
    if (optional_io) request->optional_permit = optional_io->Acquire(bytes);
    {
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->capacity_available.wait(lock, [this] {
            return state_->stopping || state_->active < state_->capacity;
        });
        if (state_->stopping) return 0;
        request->token = state_->next_token++;
        if (request->token == 0) request->token = state_->next_token++;
        state_->requests.emplace(request->token, request);
        ++state_->active;
    }

    try {
        // Admission remains on the submitting range worker. Up to the bounded
        // range-worker count can therefore expose real compact-read pressure
        // to IoScheduler, while the independent completion thread can always
        // reap prior CQEs and return their slots.
        request->accounting = std::make_unique<IoScope>(
            IoAccount::kCompactRead, bytes);
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            const bool wake = state_->pending.empty();
            state_->pending.push_back(request);
            ++state_->submitted;
            // Coalesce wake syscalls while queued work is already visible.
            if (wake) state_->SignalWork();
        }
    } catch (...) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->requests.erase(request->token);
        if (state_->active == 0) std::abort();
        --state_->active;
        state_->capacity_available.notify_one();
        throw;
    }
    return request->token;
}

ssize_t CompactionReadPipeline::Wait(Token token) {
    if (!available() || token == 0) return -1;
    std::unique_lock<std::mutex> lock(state_->mutex);
    const auto it = state_->requests.find(token);
    if (it == state_->requests.end()) return -1;
    const std::shared_ptr<State::Request> request = it->second;
    request->completion.wait(lock, [&request] { return request->complete; });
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
    stats.waiting_for_events = state_->waiting_for_events;
    return stats;
}

}  // namespace axiom
