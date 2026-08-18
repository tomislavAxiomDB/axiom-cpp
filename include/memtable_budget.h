#ifndef AXIOM_MEMTABLE_BUDGET_H
#define AXIOM_MEMTABLE_BUDGET_H

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace axiom {

// Hard byte admission for live MemtableSets.
//
// A reservation represents the maximum resident footprint granted to one
// generation, not its current allocation.  Reserving the cap up front makes
// the aggregate invariant independent of allocation timing:
//
//     sum(live_set.resident_limit) <= total_bytes
//
// Reservation is move-only and releases through RAII.  MemtableSet owns it as
// its first data member, so the reservation is returned only after all shard
// objects have shed their generation-owned memory.  The shared State also makes
// teardown safe if an exceptional construction path lets a reservation outlive
// the controller facade.
class MemtableBudgetController {
private:
    struct State {
        State(size_t total, size_t minimum, size_t alignment)
            : total_bytes(total), minimum_set_bytes(minimum), alignment_bytes(alignment) {}

        std::mutex mutex;
        std::condition_variable available;
        const size_t total_bytes;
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
    };

public:
    struct Snapshot {
        size_t total_bytes = 0;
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
    };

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

    MemtableBudgetController(size_t total_bytes, size_t minimum_set_bytes,
                             size_t alignment_bytes)
        : state_(CreateState(total_bytes, minimum_set_bytes, alignment_bytes)) {}

    MemtableBudgetController(const MemtableBudgetController&) = delete;
    MemtableBudgetController& operator=(const MemtableBudgetController&) = delete;

    // Grant as much of the preferred cap as current headroom permits, never
    // less than one viable set.  When at least two minima remain, retain one
    // minimum for the successor active generation; this preserves flush/write
    // overlap.  If only one minimum remains, grant it rather than idling useful
    // budget.  The next rotation then waits for an older set to retire.
    Reservation Reserve(size_t preferred_bytes) {
        const size_t preferred = std::max(
            state_->minimum_set_bytes,
            AlignDown(std::min(preferred_bytes, state_->total_bytes),
                      state_->alignment_bytes));
        const auto wait_start = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(state_->mutex);
        bool waited = false;
        while (state_->total_bytes - state_->reserved_bytes <
               state_->minimum_set_bytes) {
            waited = true;
            state_->available.wait(lock);
        }
        if (waited) {
            ++state_->wait_count;
            state_->wait_ns += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_start).count());
        }

        const size_t remaining = state_->total_bytes - state_->reserved_bytes;
        size_t grantable = remaining;
        if (remaining >= state_->minimum_set_bytes &&
            remaining - state_->minimum_set_bytes >=
                state_->minimum_set_bytes) {
            grantable -= state_->minimum_set_bytes;
        }
        size_t grant = AlignDown(std::min(preferred, grantable),
                                 state_->alignment_bytes);
        if (grant < state_->minimum_set_bytes) {
            // remaining itself is at least the minimum (the wait predicate),
            // so this is only possible if preserving successor headroom made
            // the preferred grant too small. Consume the final viable share.
            grant = AlignDown(std::min(preferred, remaining),
                              state_->alignment_bytes);
        }
        if (grant < state_->minimum_set_bytes ||
            grant > remaining || grant == 0) {
            throw std::logic_error("invalid memtable byte reservation");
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

    Snapshot GetSnapshot() const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return {state_->total_bytes,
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
                state_->wait_ns};
    }

private:
    static size_t AlignDown(size_t value, size_t alignment) {
        return value - value % alignment;
    }

    static std::shared_ptr<State> CreateState(size_t total_bytes,
                                               size_t minimum_set_bytes,
                                               size_t alignment_bytes) {
        if (alignment_bytes == 0) {
            throw std::invalid_argument("memtable budget alignment must be nonzero");
        }
        const size_t total = AlignDown(total_bytes, alignment_bytes);
        const size_t minimum = AlignDown(minimum_set_bytes, alignment_bytes);
        if (minimum == 0 || total < minimum) {
            throw std::invalid_argument(
                "memtable pipeline budget cannot hold one viable set");
        }
        return std::make_shared<State>(total, minimum, alignment_bytes);
    }

    std::shared_ptr<State> state_;
};

}  // namespace axiom

#endif  // AXIOM_MEMTABLE_BUDGET_H
