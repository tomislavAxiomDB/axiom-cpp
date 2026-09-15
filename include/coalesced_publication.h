#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>

namespace axiom::detail {

// Synchronously apply already-pending updates, then publish their union once.
// The elected caller detaches exactly one FIFO cohort. Later arrivals form the
// next cohort, whose leader is elected after this caller releases leadership.
// There is no collection delay, worker thread, or dynamically allocated queue.
//
// Each caller borrows its prepare callback and that callback's referenced data
// until Run returns. All callbacks run outside mutex_, with one leader at a
// time. Every publish callback supplied to this object must perform the same
// operation on the shared prepared state: only the leader's publish callback
// runs, after ALL prepares in its cohort. Publication must include every
// visibility prerequisite before returning. Callbacks must not call Run on
// this same object, or wait for another caller of this object to return.
//
// A prepare/publication exception poisons this object. Its cohort, pending
// callers, and future calls fail without replaying any prepare. Previously
// completed cohorts stay successful. The owner must join all callers before
// destroying this object, including after failure.
class CoalescedPublication {
public:
    struct Stats {
        uint64_t requests = 0;    // accepted calls; excludes poisoned rejection
        uint64_t cohorts = 0;     // attempted publications, including failure
        uint64_t max_cohort = 0;
        uint64_t queue_wait_ns = 0; // arrival through cohort capture, summed callers
        uint64_t work_ns = 0;       // prepares + publish, counted once per cohort
    };

    explicit CoalescedPublication(bool timing = false) : timing_(timing) {}

    template <typename Prepare, typename Publish>
    void Run(Prepare&& prepare, Publish&& publish) {
        // Reference members preserve mutable/const and move-only callables
        // without copying, allocating, or storing them past this call.
        struct BorrowedPrepare { Prepare& callback; } borrowed{prepare};
        Request request;
        if (timing_) request.queued = std::chrono::steady_clock::now();
        request.context = &borrowed;
        request.prepare = [](void* context) {
            static_cast<BorrowedPrepare*>(context)->callback();
        };

        std::unique_lock<std::mutex> lock(mutex_);
        if (error_) std::rethrow_exception(error_);
        if (tail_ != nullptr) tail_->next = &request;
        else head_ = &request;
        tail_ = &request;
        ++pending_count_;
        ++stats_.requests;

        while (!request.done) {
            // Check done first: a later cohort can fail before an already
            // successful follower reacquires this mutex to return.
            if (error_) std::rethrow_exception(error_);
            if (leader_) {
                completed_.wait(lock, [&] {
                    return request.done || error_ || !leader_;
                });
                continue;
            }

            leader_ = true;
            Request* cohort = head_;
            head_ = tail_ = nullptr;
            ++stats_.cohorts;
            stats_.max_cohort = std::max(stats_.max_cohort, pending_count_);
            pending_count_ = 0;
            if (timing_) {
                const auto captured = std::chrono::steady_clock::now();
                for (Request* item = cohort; item != nullptr; item = item->next)
                    stats_.queue_wait_ns += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            captured - item->queued).count());
            }
            lock.unlock();

            const auto work_begin = timing_ ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
            std::exception_ptr failure;
            try {
                for (Request* item = cohort; item != nullptr; item = item->next)
                    item->prepare(item->context);
                publish();
            } catch (...) {
                failure = std::current_exception();
            }
            const uint64_t work_ns = timing_ ? static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - work_begin).count()) : 0;

            lock.lock();
            stats_.work_ns += work_ns;
            if (failure) {
                error_ = failure;
                ReleaseRequests(cohort, false);
                ReleaseRequests(head_, false);
                head_ = tail_ = nullptr;
                pending_count_ = 0;
            } else {
                ReleaseRequests(cohort, true);
            }
            // No borrowed request is accessed after releasing this mutex:
            // notified callers may immediately destroy their stack frames.
            leader_ = false;
            completed_.notify_all();
            if (failure) std::rethrow_exception(failure);
            // Our own request was enqueued before this cohort was detached.
            // Return after this one cohort, even when more callers are queued.
            return;
        }
    }

    Stats GetStats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    const void* mutex_address() const noexcept { return &mutex_; }

private:
    struct Request {
        Request* next = nullptr;
        void* context = nullptr;
        void (*prepare)(void*) = nullptr;
        bool done = false;  // mutex_; true only after successful publication
        std::chrono::steady_clock::time_point queued{};
    };
    static_assert(sizeof(Request) <= 64,
                  "publication requests must remain fixed stack controls");

    // mutex_ is held. Clear every intrusive link before a caller can return.
    static void ReleaseRequests(Request* item, bool success) noexcept {
        while (item != nullptr) {
            Request* next = item->next;
            item->next = nullptr;
            item->done = success;
            item = next;
        }
    }

    const bool timing_;
    mutable std::mutex mutex_;
    std::condition_variable completed_;
    Request* head_ = nullptr;
    Request* tail_ = nullptr;
    uint64_t pending_count_ = 0;
    bool leader_ = false;
    std::exception_ptr error_;
    Stats stats_;
};

static_assert(sizeof(CoalescedPublication) <= 256,
              "publication coordinator must fit fixed transfer controls");

}  // namespace axiom::detail
