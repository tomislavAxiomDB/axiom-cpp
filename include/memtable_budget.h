#ifndef AXIOM_MEMTABLE_BUDGET_H
#define AXIOM_MEMTABLE_BUDGET_H

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace axiom {

// Hard byte admission for live MemtableSets and resident compaction workspace.
//
// A reservation represents the maximum resident footprint granted to one
// generation, not its current allocation.  Reserving the cap up front makes
// the aggregate invariant independent of allocation timing:
//
//     sum(live_set.resident_limit) + elastic_cache <= memtable_limit_bytes
//     compaction_workspace <= total_bytes - memtable_limit_bytes
//     sum(live_set.resident_limit) + elastic_cache + compaction_workspace <= total_bytes
//
// The two sub-budgets are deliberately non-borrowing. A fold is part of the
// dependency chain that lets immutable memtables flush and retire; making fold
// admission wait for those same memtables creates a circular wait at a full
// tier. Reserved workspace can wait only for older workspace to finish.
//
// Reservation is move-only and releases through RAII.  MemtableSet owns it as
// its first data member, so the reservation is returned only after all shard
// objects have shed their generation-owned memory.  The shared State also makes
// teardown safe if an exceptional construction path lets a reservation outlive
// the controller facade.
class MemtableBudgetController {
public:
    // Called without the admission mutex. Implementations must release physical
    // cache storage BEFORE returning its charge, and must not depend on flush,
    // I/O completion, memtable retirement, or another admission to do so.
    struct ReclaimableCache {
        virtual ~ReclaimableCache() = default;
        virtual void Reclaim(size_t bytes) = 0;
    };

private:
    struct State {
        State(size_t total, size_t memtable_limit, size_t minimum,
              size_t alignment)
            : total_bytes(total), memtable_limit_bytes(memtable_limit),
              minimum_set_bytes(minimum), alignment_bytes(alignment) {}

        std::mutex mutex;
        // Only one workspace request publishes priority at a time.  Active
        // workspace reservations may still overlap when the byte gate admits
        // them; serializing request publication keeps pending-byte priority
        // exact without a heap-allocated waiter queue.
        std::mutex workspace_request_mutex;
        std::condition_variable available;
        const size_t total_bytes;
        const size_t memtable_limit_bytes;
        const size_t minimum_set_bytes;
        const size_t alignment_bytes;
        size_t reserved_bytes = 0;
        size_t peak_reserved_bytes = 0;
        size_t live_reservations = 0;
        size_t peak_live_reservations = 0;
        size_t last_grant_bytes = 0;
        size_t minimum_grant_bytes = 0;
        size_t maximum_grant_bytes = 0;
        uint64_t grant_count = 0;
        uint64_t shrunk_grant_count = 0;
        uint64_t wait_count = 0;
        uint64_t wait_ns = 0;
        size_t workspace_reserved_bytes = 0;
        size_t workspace_peak_reserved_bytes = 0;
        size_t workspace_live_reservations = 0;
        size_t workspace_peak_live_reservations = 0;
        size_t pending_workspace_bytes = 0;
        uint64_t workspace_grant_count = 0;
        uint64_t workspace_wait_count = 0;
        uint64_t workspace_wait_ns = 0;
        uint64_t workspace_cancel_count = 0;
        std::weak_ptr<ReclaimableCache> cache;
        size_t cache_reserved_bytes = 0;
        size_t cache_peak_reserved_bytes = 0;
        size_t pending_memtables = 0;
        uint64_t cache_reclaims = 0;
        uint64_t cache_reclaim_ns = 0;
    };

public:
    struct Snapshot {
        size_t total_bytes = 0;
        size_t memtable_limit_bytes = 0;
        size_t minimum_set_bytes = 0;
        size_t reserved_bytes = 0;
        size_t peak_reserved_bytes = 0;
        size_t live_reservations = 0;
        size_t peak_live_reservations = 0;
        size_t last_grant_bytes = 0;
        size_t minimum_grant_bytes = 0;
        size_t maximum_grant_bytes = 0;
        uint64_t grant_count = 0;
        uint64_t shrunk_grant_count = 0;
        uint64_t wait_count = 0;
        uint64_t wait_ns = 0;
        size_t workspace_reserved_bytes = 0;
        size_t workspace_peak_reserved_bytes = 0;
        size_t workspace_live_reservations = 0;
        size_t workspace_peak_live_reservations = 0;
        size_t pending_workspace_bytes = 0;
        uint64_t workspace_grant_count = 0;
        uint64_t workspace_wait_count = 0;
        uint64_t workspace_wait_ns = 0;
        uint64_t workspace_cancel_count = 0;
        size_t cache_reserved_bytes = 0;
        size_t cache_peak_reserved_bytes = 0;
        size_t pending_memtables = 0;
        uint64_t cache_reclaims = 0;
        uint64_t cache_reclaim_ns = 0;
    };

    // One elastic cache per controller. Its owner serializes changes to this
    // token. The shared state survives the facade; State holds only a weak
    // reclaimer reference, so there is no ownership cycle.
    class CacheReservation {
    public:
        CacheReservation() = default;
        CacheReservation(const CacheReservation&) = delete;
        CacheReservation& operator=(const CacheReservation&) = delete;
        CacheReservation(CacheReservation&& other) noexcept
            : state_(std::move(other.state_)), bytes_(other.bytes_) {
            other.bytes_ = 0;
        }
        CacheReservation& operator=(CacheReservation&& other) noexcept {
            if (this != &other) {
                Release(bytes_);
                state_ = std::move(other.state_);
                bytes_ = other.bytes_;
                other.bytes_ = 0;
            }
            return *this;
        }
        ~CacheReservation() { Release(bytes_); }
        size_t bytes() const { return bytes_; }
        bool TryGrow(size_t bytes, size_t write_headroom) {
            if (!state_ || !bytes) return false;
            std::lock_guard<std::mutex> lock(state_->mutex);
            const size_t free = state_->memtable_limit_bytes -
                state_->reserved_bytes - state_->cache_reserved_bytes;
            if (state_->pending_memtables || bytes > free ||
                write_headroom > free - bytes) return false;
            state_->cache_reserved_bytes += bytes;
            bytes_ += bytes;
            state_->cache_peak_reserved_bytes = std::max(
                state_->cache_peak_reserved_bytes, state_->cache_reserved_bytes);
            return true;
        }
        void Release(size_t bytes) noexcept {
            if (!bytes) return;
            if (!state_ || bytes > bytes_) std::terminate();
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                if (bytes > state_->cache_reserved_bytes) std::terminate();
                state_->cache_reserved_bytes -= bytes;
                bytes_ -= bytes;
            }
            state_->available.notify_all();
        }
    private:
        friend class MemtableBudgetController;
        explicit CacheReservation(std::shared_ptr<State> state)
            : state_(std::move(state)) {}
        std::shared_ptr<State> state_;
        size_t bytes_ = 0;
    };

    CacheReservation AttachCache(const std::shared_ptr<ReclaimableCache>& cache) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!cache || !state_->cache.expired() || state_->cache_reserved_bytes)
            throw std::logic_error("memtable budget already has an elastic cache");
        state_->cache = cache;
        return CacheReservation(state_);
    }

    class Reservation {
    public:
        Reservation() = default;
        Reservation(const Reservation&) = delete;
        Reservation& operator=(const Reservation&) = delete;

        Reservation(Reservation&& other) noexcept
            : state_(std::move(other.state_)), bytes_(other.bytes_) {
            other.bytes_ = 0;
        }

        Reservation& operator=(Reservation&& other) noexcept {
            if (this == &other) return *this;
            Reset();
            state_ = std::move(other.state_);
            bytes_ = other.bytes_;
            other.bytes_ = 0;
            return *this;
        }

        ~Reservation() { Reset(); }

        size_t bytes() const noexcept { return bytes_; }
        explicit operator bool() const noexcept { return bytes_ != 0; }

        void Reset() noexcept {
            if (!state_ || bytes_ == 0) return;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                if (bytes_ > state_->reserved_bytes ||
                    state_->live_reservations == 0) {
                    // Accounting corruption is not recoverable: continuing
                    // would silently void the hard memory bound.
                    std::terminate();
                }
                state_->reserved_bytes -= bytes_;
                --state_->live_reservations;
            }
            bytes_ = 0;
            state_->available.notify_all();
            state_.reset();
        }

    private:
        friend class MemtableBudgetController;
        Reservation(std::shared_ptr<State> state, size_t bytes)
            : state_(std::move(state)), bytes_(bytes) {}

        std::shared_ptr<State> state_;
        size_t bytes_ = 0;
    };

    class WorkspaceReservation {
    public:
        WorkspaceReservation() = default;
        WorkspaceReservation(const WorkspaceReservation&) = delete;
        WorkspaceReservation& operator=(const WorkspaceReservation&) = delete;

        WorkspaceReservation(WorkspaceReservation&& other) noexcept
            : state_(std::move(other.state_)), bytes_(other.bytes_) {
            other.bytes_ = 0;
        }

        WorkspaceReservation& operator=(WorkspaceReservation&& other) noexcept {
            if (this == &other) return *this;
            Reset();
            state_ = std::move(other.state_);
            bytes_ = other.bytes_;
            other.bytes_ = 0;
            return *this;
        }

        ~WorkspaceReservation() { Reset(); }

        size_t bytes() const noexcept { return bytes_; }
        explicit operator bool() const noexcept { return bytes_ != 0; }

        void Reset() noexcept {
            if (!state_ || bytes_ == 0) return;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                if (bytes_ > state_->workspace_reserved_bytes ||
                    state_->workspace_live_reservations == 0) {
                    std::terminate();
                }
                state_->workspace_reserved_bytes -= bytes_;
                --state_->workspace_live_reservations;
            }
            bytes_ = 0;
            state_->available.notify_all();
            state_.reset();
        }

    private:
        friend class MemtableBudgetController;
        WorkspaceReservation(std::shared_ptr<State> state, size_t bytes)
            : state_(std::move(state)), bytes_(bytes) {}

        std::shared_ptr<State> state_;
        size_t bytes_ = 0;
    };

    MemtableBudgetController(size_t memtable_limit_bytes,
                             size_t minimum_set_bytes,
                             size_t alignment_bytes,
                             size_t total_bytes = 0)
        : state_(CreateState(memtable_limit_bytes, minimum_set_bytes,
                             alignment_bytes, total_bytes)) {}

    MemtableBudgetController(const MemtableBudgetController&) = delete;
    MemtableBudgetController& operator=(const MemtableBudgetController&) = delete;

    // Grant as much of the preferred cap as current headroom permits, never
    // less than one viable set.  When at least two minima remain, retain one
    // minimum for the successor active generation; this preserves flush/write
    // overlap.  If only one minimum remains, grant it rather than idling useful
    // budget.  The next rotation then waits for an older set to retire.
    Reservation Reserve(size_t preferred_bytes,
                        const std::function<bool()>& should_cancel = {}) {
        const size_t preferred = std::max(
            state_->minimum_set_bytes,
            AlignDown(std::min(preferred_bytes,
                               state_->memtable_limit_bytes),
                      state_->alignment_bytes));
        const auto wait_start = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(state_->mutex);
        ++state_->pending_memtables;
        // Declared after lock: exception unwinding clears priority while the
        // state mutex is held. Cache reclamation restores the lock on failure.
        struct Pending {
            State& state;
            ~Pending() { --state.pending_memtables; }
        } pending{*state_};
        bool waited = false;
        auto can_reserve = [this] {
            return state_->reserved_bytes <=
                       state_->memtable_limit_bytes &&
                   state_->memtable_limit_bytes - state_->reserved_bytes >=
                       state_->minimum_set_bytes;
        };
        size_t grant = 0;
        for (;;) {
            while (!can_reserve() && !(should_cancel && should_cancel())) {
                waited = true;
                state_->available.wait(lock);
            }
            if (should_cancel && should_cancel()) return {};
            const size_t remaining =
                state_->memtable_limit_bytes - state_->reserved_bytes;
            size_t grantable = remaining;
            if (remaining - state_->minimum_set_bytes >= state_->minimum_set_bytes)
                grantable -= state_->minimum_set_bytes;
            grant = AlignDown(std::min(preferred, grantable), state_->alignment_bytes);
            if (grant < state_->minimum_set_bytes)
                grant = AlignDown(std::min(preferred, remaining), state_->alignment_bytes);
            if (grant < state_->minimum_set_bytes || grant > remaining || grant == 0)
                throw std::logic_error("invalid memtable byte reservation");

            // Compute precisely the same grant as without caching. Cache loans
            // may never shrink a generation or make it wait for a flush.
            if (state_->cache_reserved_bytes <= remaining - grant) break;
            const size_t reclaim = state_->cache_reserved_bytes - (remaining - grant);
            auto cache = state_->cache.lock();
            if (!cache) {
                // The last owner is destroying/unmapping its cache. Its token
                // notifies after actual release. Priority prevents regrowth.
                state_->available.wait(lock);
                continue;
            }
            lock.unlock();
            const auto reclaim_start = std::chrono::steady_clock::now();
            try { cache->Reclaim(reclaim); }
            catch (...) { cache.reset(); lock.lock(); throw; }
            const auto reclaim_end = std::chrono::steady_clock::now();
            // Never destroy the last cache owner under the budget mutex: its
            // destructor returns the remaining loan through that same mutex.
            cache.reset();
            lock.lock();
            ++state_->cache_reclaims;
            state_->cache_reclaim_ns += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    reclaim_end - reclaim_start).count());
        }
        if (waited) {
            ++state_->wait_count;
            state_->wait_ns += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_start).count());
        }

        state_->reserved_bytes += grant;
        ++state_->live_reservations;
        state_->peak_reserved_bytes =
            std::max(state_->peak_reserved_bytes, state_->reserved_bytes);
        state_->peak_live_reservations =
            std::max(state_->peak_live_reservations, state_->live_reservations);
        state_->last_grant_bytes = grant;
        state_->minimum_grant_bytes = state_->grant_count == 0
            ? grant : std::min(state_->minimum_grant_bytes, grant);
        state_->maximum_grant_bytes =
            std::max(state_->maximum_grant_bytes, grant);
        ++state_->grant_count;
        if (grant < preferred) ++state_->shrunk_grant_count;
        return Reservation(state_, grant);
    }

    // Pair an external cancellation predicate with this same wait mutex.
    // Existing owners keep their full charges; only new admission is woken.
    void NotifyAdmissionWaiters() noexcept {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->available.notify_all();
    }

    // Reserve resident compaction workspace from its dedicated part of the
    // process-pipeline bound. The request never waits for memtables; that is a
    // liveness requirement because this compaction may be what lets them drain.
    // Cancellation is polled only while waiting for older workspace and returns
    // an empty token.
    WorkspaceReservation ReserveWorkspace(
        size_t requested_bytes,
        const std::function<bool()>& should_cancel = {}) {
        if (requested_bytes == 0) return {};
        const size_t bytes = AlignUp(requested_bytes,
                                     state_->alignment_bytes);
        const size_t workspace_limit =
            state_->total_bytes - state_->memtable_limit_bytes;
        if (bytes > workspace_limit) {
            throw std::length_error(
                "compaction workspace exceeds its dedicated resident budget");
        }

        std::unique_lock<std::mutex> request_lock(
            state_->workspace_request_mutex);
        const auto wait_start = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(state_->mutex);
        if (state_->pending_workspace_bytes != 0) std::terminate();
        state_->pending_workspace_bytes = bytes;
        bool waited = false;
        for (;;) {
            if (should_cancel && should_cancel()) {
                state_->pending_workspace_bytes = 0;
                if (waited) {
                    ++state_->workspace_wait_count;
                    state_->workspace_wait_ns += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - wait_start)
                            .count());
                }
                ++state_->workspace_cancel_count;
                lock.unlock();
                state_->available.notify_all();
                return {};
            }
            if (state_->workspace_reserved_bytes <= workspace_limit &&
                workspace_limit - state_->workspace_reserved_bytes >= bytes)
                break;
            waited = true;
            state_->available.wait_for(lock, std::chrono::milliseconds(50));
        }
        if (waited) {
            ++state_->workspace_wait_count;
            state_->workspace_wait_ns += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_start).count());
        }
        state_->pending_workspace_bytes = 0;
        state_->workspace_reserved_bytes += bytes;
        ++state_->workspace_live_reservations;
        state_->workspace_peak_reserved_bytes = std::max(
            state_->workspace_peak_reserved_bytes,
            state_->workspace_reserved_bytes);
        state_->workspace_peak_live_reservations = std::max(
            state_->workspace_peak_live_reservations,
            state_->workspace_live_reservations);
        ++state_->workspace_grant_count;
        lock.unlock();
        state_->available.notify_all();
        return WorkspaceReservation(state_, bytes);
    }

    Snapshot GetSnapshot() const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return {state_->total_bytes,
                state_->memtable_limit_bytes,
                state_->minimum_set_bytes,
                state_->reserved_bytes,
                state_->peak_reserved_bytes,
                state_->live_reservations,
                state_->peak_live_reservations,
                state_->last_grant_bytes,
                state_->minimum_grant_bytes,
                state_->maximum_grant_bytes,
                state_->grant_count,
                state_->shrunk_grant_count,
                state_->wait_count,
                state_->wait_ns,
                state_->workspace_reserved_bytes,
                state_->workspace_peak_reserved_bytes,
                state_->workspace_live_reservations,
                state_->workspace_peak_live_reservations,
                state_->pending_workspace_bytes,
                state_->workspace_grant_count,
                state_->workspace_wait_count,
                state_->workspace_wait_ns,
                state_->workspace_cancel_count,
                state_->cache_reserved_bytes,
                state_->cache_peak_reserved_bytes,
                state_->pending_memtables,
                state_->cache_reclaims,
                state_->cache_reclaim_ns};
    }

private:
    static size_t AlignDown(size_t value, size_t alignment) {
        return value - value % alignment;
    }

    static size_t AlignUp(size_t value, size_t alignment) {
        const size_t remainder = value % alignment;
        if (remainder == 0) return value;
        const size_t delta = alignment - remainder;
        if (value > static_cast<size_t>(-1) - delta)
            throw std::overflow_error("memory budget alignment overflows");
        return value + delta;
    }

    static std::shared_ptr<State> CreateState(size_t memtable_limit_bytes,
                                               size_t minimum_set_bytes,
                                               size_t alignment_bytes,
                                               size_t total_bytes) {
        if (alignment_bytes == 0) {
            throw std::invalid_argument("memtable budget alignment must be nonzero");
        }
        const size_t memtable_limit =
            AlignDown(memtable_limit_bytes, alignment_bytes);
        const size_t requested_total = total_bytes == 0
            ? memtable_limit_bytes : total_bytes;
        const size_t total = AlignDown(requested_total, alignment_bytes);
        const size_t minimum = AlignDown(minimum_set_bytes, alignment_bytes);
        if (minimum == 0 || memtable_limit < minimum) {
            throw std::invalid_argument(
                "memtable pipeline budget cannot hold one viable set");
        }
        if (total < memtable_limit) {
            throw std::invalid_argument(
                "resident pipeline budget is below memtable limit");
        }
        return std::make_shared<State>(total, memtable_limit, minimum,
                                       alignment_bytes);
    }

    std::shared_ptr<State> state_;
};

}  // namespace axiom

#endif  // AXIOM_MEMTABLE_BUDGET_H
