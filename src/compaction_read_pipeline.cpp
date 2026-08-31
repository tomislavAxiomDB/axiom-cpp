#include "compaction_read_pipeline.h"

#include "io_account.h"
#include "vma_name.h"

#include <liburing.h>
#include <pthread.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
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
        std::unique_ptr<IoScope> accounting;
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
        ring_ok = true;
        try {
            worker = std::thread(&State::WorkerMain, this);
        } catch (...) {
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
        }
        work_available.notify_all();
        capacity_available.notify_all();
        if (worker.joinable()) worker.join();
        io_uring_queue_exit(&ring);
    }

    void WorkerMain() {
#if defined(__linux__)
        (void)pthread_setname_np(pthread_self(), "axiom-cmp-io");
#endif
        NameCurrentThreadStack();
        for (;;) {
            std::shared_ptr<Request> request;
            bool wait_for_completion = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                work_available.wait(lock, [this] {
                    return stopping || !pending.empty() || kernel_inflight != 0;
                });
                if (stopping && pending.empty() && kernel_inflight == 0)
                    return;
                if (!pending.empty() && kernel_inflight < capacity) {
                    request = std::move(pending.front());
                    pending.pop_front();
                } else if (kernel_inflight != 0) {
                    wait_for_completion = true;
                }
            }
            if (request) {
                SubmitKernel(request);
            } else if (wait_for_completion) {
                HarvestOne();
            }
        }
    }

    void SubmitKernel(const std::shared_ptr<Request>& request) {
        io_uring_sqe* sqe = io_uring_get_sqe(&ring);
        if (sqe == nullptr) {
            // Every earlier SQE is submitted immediately and accepted depth
            // never exceeds the ring size. This is an internal shape violation.
            std::abort();
        }
        io_uring_prep_read(sqe, request->fd, request->buffer,
                           static_cast<unsigned>(request->bytes),
                           request->offset);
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
        work_available.notify_one();
    }

    void HarvestOne() {
        io_uring_cqe* cqe = nullptr;
        int rc;
        do {
            rc = io_uring_wait_cqe(&ring, &cqe);
        } while (rc == -EINTR);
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
        }

        // A scheduler slot describes a kernel operation, not the time until a
        // cursor next asks for its data. Settle at CQE harvest before making
        // completion visible to Wait().
        request->accounting->Settle(result);
        request->accounting.reset();

        {
            std::lock_guard<std::mutex> lock(mutex);
            request->result = result;
            request->complete = true;
            --kernel_inflight;
            if (active == 0) std::abort();
            --active;
            ++completed;
        }
        request->completion.notify_all();
        capacity_available.notify_one();
        work_available.notify_one();
    }

    const size_t capacity;
    io_uring ring{};
    bool ring_ok = false;
    mutable std::mutex mutex;
    std::condition_variable work_available;
    std::condition_variable capacity_available;
    std::deque<std::shared_ptr<Request>> pending;
    std::unordered_map<Token, std::shared_ptr<Request>> requests;
    bool stopping = false;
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
    int fd, void* buffer, size_t bytes, off_t offset) {
    if (!available() || fd < 0 || buffer == nullptr || bytes == 0 ||
        bytes > UINT_MAX)
        return 0;

    auto request = std::make_shared<State::Request>();
    request->fd = fd;
    request->buffer = buffer;
    request->bytes = bytes;
    request->offset = offset;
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
            state_->pending.push_back(request);
            ++state_->submitted;
        }
    } catch (...) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->requests.erase(request->token);
        if (state_->active == 0) std::abort();
        --state_->active;
        state_->capacity_available.notify_one();
        throw;
    }
    state_->work_available.notify_one();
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
    return stats;
}

}  // namespace axiom
