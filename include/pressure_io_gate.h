#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>

namespace axiom {

// Order READY requests by pressure-weighted transfer cost. An operation that
// has already been admitted does not participate in this decision: its I/O
// completion is never a prerequisite for selecting another ready request.
//
// This is admission ordering, not a device-depth controller. Existing callers,
// cursor buffers and submission rings bound the work that can be submitted.
// In particular, a queue's hardware tag count is not a measurement of productive
// device concurrency. We neither infer capacity from current occupancy nor
// introduce an arbitrary queue-depth limit.
//
// Producers publish stack-owned requests without a shared mutex. One producer
// selects the published requests; other producers can then issue their I/O in
// parallel. The selector owns no I/O buffers and never performs or waits for
// I/O. Only a contending producer can sleep, on its own request's condition
// variable. Completion takes no selector lock and wakes no admission waiters.
//
// Each finite set of published requests is drained before taking more arrivals.
// Within it, weighted virtual finish times order the per-pipeline FIFOs. Zero
// pressure is best effort, but also drains before the next set of arrivals.
// Thus even zero-pressure requests cannot be excluded by continuous arrivals.
// Unused service is not banked, and no historical penalty survives an empty
// ready queue. This policy orders admission; it does not promise proportional
// device bandwidth after the kernel has accepted the requests.
class PressureIoGate {
public:
    enum Pipe : size_t { kCaller, kMergeRead, kMergeWrite, kFlush, kPipes };
    using Weights = std::array<long double, kPipes>;

    struct Result {
        // Nonzero only for queued work. Concurrent admissions from a single
        // pipeline need no total order and must not serialize to manufacture one.
        uint64_t order = 0;
        bool contended = false;
        bool competing_pipes = false;
    };

    template <class ReadWeights, class Waiting>
    Result Acquire(Pipe pipe, uint64_t units, ReadWeights read_weights,
                   Waiting waiting) {
        // A selector admitting this same pipeline does not need exclusive
        // access: there is no priority decision between these requests. Keep
        // sharing after selection becomes idle, too. Repeatedly claiming an
        // idle selector can otherwise create a queue of same-pipeline requests
        // whose handoffs keep that unnecessary queue alive.
        // Published work disables sharing. Rechecking the selector prevents
        // an emptied arrival stack from looking idle while a captured set is
        // being ordered. Requests that race publication may already be
        // admitted; this does not revoke permission or impose I/O ordering.
        while (arrivals_.load(std::memory_order_acquire) == nullptr) {
            if (CanShare(pipe)) return {};
            if (selecting_.load(std::memory_order_acquire) != kIdle) break;
            if (!TryOwn(pipe)) continue;
            if (arrivals_.load(std::memory_order_acquire) == nullptr) {
                last_pipe_.store(pipe, std::memory_order_relaxed);
                PassSelection();
                return {};
            }
            PassSelection();
            break;
        }

        Request request(pipe, units);
        Request* head = arrivals_.load(std::memory_order_relaxed);
        do {
            request.next = head;
        } while (!arrivals_.compare_exchange_weak(
            head, &request, std::memory_order_seq_cst, std::memory_order_relaxed));
        Help(read_weights);

        std::unique_lock<std::mutex> lock(request.mutex);
        for (;;) {
            if (request.selected) return {request.order, true, request.competing_pipes};
            if (request.selector) {
                request.selector = false;
                lock.unlock();
                SelectBatch(read_weights);
                lock.lock();
                continue;
            }
            waiting(true);
            request.ready.wait(lock, [&] { return request.selected || request.selector; });
            waiting(false);
        }
    }

private:
    friend struct PressureIoGateTestPeer;

    struct Request {
        Request(Pipe p, uint64_t n) : pipe(p), units(n) {}
        Request* next = nullptr;
        const Pipe pipe;
        const uint64_t units;
        std::mutex mutex;
        std::condition_variable ready;
        uint64_t order = 0;
        bool selected = false;
        bool selector = false;
        bool competing_pipes = false;
    };

    // Pure selection state, also exercised with deterministic ready lists.
    struct Selection {
        std::array<long double, kPipes> finish{};

        size_t Next(const std::array<Request*, kPipes>& heads,
                    const Weights& weights) {
            size_t best = kPipes;
            long double earliest = std::numeric_limits<long double>::infinity();
            for (size_t p = 0; p < kPipes; ++p) {
                if (!heads[p] || weights[p] <= 0) continue;
                const long double next = finish[p] + heads[p]->units / weights[p];
                if (next < earliest) {
                    best = p;
                    earliest = next;
                }
            }
            if (best != kPipes) {
                finish[best] = earliest;
                return best;
            }
            // Every positive-pressure FIFO is empty. The finite remaining
            // best-effort FIFOs must drain too, without a pressure floor.
            for (size_t p = 0; p < kPipes; ++p)
                if (heads[p]) return p;
            return kPipes;
        }
    };

    static constexpr unsigned kIdle = kPipes;
    static constexpr unsigned kSelecting = kPipes + 1;

    bool CanShare(Pipe pipe) const {
        const unsigned owner = selecting_.load(std::memory_order_acquire);
        if (owner != pipe &&
            (owner != kIdle || last_pipe_.load(std::memory_order_relaxed) != pipe))
            return false;
        return arrivals_.load(std::memory_order_acquire) == nullptr &&
               selecting_.load(std::memory_order_acquire) == owner;
    }

    bool TryOwn(unsigned state = kSelecting) {
        unsigned expected = kIdle;
        return selecting_.compare_exchange_strong(
            expected, state, std::memory_order_seq_cst, std::memory_order_seq_cst);
    }

    void PassSelection() {
        for (;;) {
            Request* next = arrivals_.load(std::memory_order_acquire);
            if (next) {
                // Stop same-pipeline sharing BEFORE the next selector can
                // detach this list. A detached mixed list is still ready work.
                selecting_.store(kSelecting, std::memory_order_release);
                // Hand selection of the next finite group to one of its
                // producers. A continuous arrival stream must not retain
                // this producer as a dispatcher indefinitely before its I/O.
                // This grants responsibility, not I/O admission or capacity.
                std::lock_guard<std::mutex> lock(next->mutex);
                next->selector = true;
                next->ready.notify_one();
                return;
            }
            // Publication and retirement form a two-atomic handshake. Merely
            // using release stores and acquire loads lets BOTH sides miss:
            // a producer sees the old owner and sleeps, while that owner sees
            // an empty arrival list and leaves the gate idle forever.
            // Keep these four operations in one SC order: publish the request,
            // try ownership (including failure), retire, recheck arrivals.
            // Missing the publication forces the producer's ownership check
            // after retirement; missing retirement forces this check to see
            // the publication. Either side then supplies a selector. Sharing
            // an uncontended pipeline still uses only loads, and no device I/O
            // completion participates in selection or wakeup.
            selecting_.store(kIdle, std::memory_order_seq_cst);
            if (arrivals_.load(std::memory_order_seq_cst) == nullptr || !TryOwn())
                return;
        }
    }

    template <class ReadWeights>
    void Help(ReadWeights read_weights) {
        if (TryOwn()) SelectBatch(read_weights);
    }

    template <class ReadWeights>
    void SelectBatch(ReadWeights read_weights) {
        Request* batch = arrivals_.exchange(nullptr, std::memory_order_acquire);
        // Reverse the publication stack into per-pipeline FIFO order.
        // No allocation: each waiting producer supplies its own node.
        std::array<Request*, kPipes> heads{};
        while (batch) {
            Request* next = batch->next;
            batch->next = heads[batch->pipe];
            heads[batch->pipe] = batch;
            batch = next;
        }
        const Weights weights = read_weights();
        size_t active_pipes = 0;
        for (const auto* head : heads) active_pipes += head != nullptr;
        Selection selection;
        unsigned last_pipe = kIdle;
        for (;;) {
            const size_t p = selection.Next(heads, weights);
            if (p == kPipes) break;
            last_pipe = p;
            Request* request = heads[p];
            heads[p] = request->next;
            // Notify while holding this request's mutex. The owner cannot
            // destroy its stack node until it reacquires the mutex; after
            // unlocking, the selector must never access this node again.
            std::lock_guard<std::mutex> lock(request->mutex);
            request->order = ++order_;
            request->competing_pipes = active_pipes > 1;
            request->selected = true;
            request->ready.notify_one();
        }
        if (last_pipe != kIdle)
            last_pipe_.store(last_pipe, std::memory_order_relaxed);
        PassSelection();
    }

    std::atomic<Request*> arrivals_{nullptr};
    std::atomic<unsigned> selecting_{kIdle};
    // An idle-state sharing hint, never a capacity, priority or service debt.
    // A published request or active mixed selector always disables sharing.
    std::atomic<unsigned> last_pipe_{kIdle};
    uint64_t order_ = 0;  // Queued selections only; accessed by their selector.
};

}  // namespace axiom
