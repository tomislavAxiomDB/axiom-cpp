#pragma once

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>
#if defined(__x86_64__)
#include <cpuid.h>
#endif

namespace axiom {
namespace detail {

// The clock and idle generation change together. Only refill/refund accesses
// the pair; spending prepaid service reads the aligned low word with MOV.
// Using explicit native operations avoids a hidden libatomic mutex and avoids
// CMPXCHG16B on every ordinary write. Unsupported machines use exact 64-bit
// pacing, without prepayment or a substitute shared refill lock.
class alignas(64) NativePaceClock {
public:
    struct alignas(16) Value { uint64_t clock = 0, epoch = 0; };
    static bool Available() noexcept {
#if defined(__x86_64__)
        unsigned a, b, c, d;
        return __get_cpuid(1, &a, &b, &c, &d) && (c & bit_CMPXCHG16B);
#else
        return false;
#endif
    }
    uint64_t ReadClock() const noexcept {
#if defined(__x86_64__)
        uint64_t result;
        __asm__ volatile("movq %1, %0" : "=r"(result) : "m"(value_.clock) : "memory");
        return result;
#else
        return 0; // Unreachable: callers select exact pacing on this platform.
#endif
    }
    uint64_t ReadEpoch() const noexcept {
#if defined(__x86_64__)
        uint64_t result;
        __asm__ volatile("movq %1, %0" : "=r"(result) : "m"(value_.epoch) : "memory");
        return result;
#else
        return 0;
#endif
    }
    bool CompareClockExchange(uint64_t& expected, uint64_t desired) noexcept {
#if defined(__x86_64__)
        bool equal;
        __asm__ volatile("lock cmpxchgq %3, %1"
            : "=@ccz"(equal), "+m"(value_.clock), "+a"(expected)
            : "r"(desired) : "memory");
        return equal;
#else
        (void)expected; (void)desired;
        return false;
#endif
    }
    bool CompareExchange(Value& expected, Value desired) noexcept {
#if defined(__x86_64__)
        bool equal;
        __asm__ volatile("lock cmpxchg16b %1"
            : "=@ccz"(equal), "+m"(value_), "+a"(expected.clock), "+d"(expected.epoch)
            : "b"(desired.clock), "c"(desired.epoch) : "memory");
        return equal;
#else
        (void)expected; (void)desired;
        return false;
#endif
    }
    Value Read() const noexcept {
        // Epochs increase only in the single atomic reset operation. No
        // writer owns an odd/in-progress epoch that could hold up a reader.
        // Validate read-only word loads instead of acquiring the clock's
        // cache line exclusively just to read a refill's starting state.
        for (;;) {
            const uint64_t epoch = ReadEpoch();
            const uint64_t clock = ReadClock();
            if (ReadEpoch() == epoch) return {clock, epoch};
        }
    }
private:
    Value value_;
};
static_assert(sizeof(NativePaceClock::Value) == 16);
static_assert(alignof(NativePaceClock::Value) == 16);
} // namespace detail

// All unused service fits within one measured sleep granularity. Registration
// divides that allowance before publishing a new writer. Ordinary refill owns
// only that writer's mutex and atomically charges the clock; it never waits for
// another writer's refill or the shared administration mutex.
class BatchedWritePacer {
    friend struct BatchedWritePacerTestPeer;
public:
    struct Totals {
        uint64_t count = 0, total_ns = 0, max_ns = 0, queue = 0, tier = 0;
    };
private:
    struct alignas(64) Slot {
        std::atomic<uint64_t> remaining{0};
        std::atomic<uint64_t> count{0}, total_ns{0}, max_ns{0}, queue{0}, tier{0};
        // Refill and registration/retirement resize this slot under its own
        // mutex. The registered writer alone changes epoch. Fast consumption
        // races only with a resize, using remaining's compare/exchange.
        alignas(64) std::mutex refill_mutex;
        uint64_t quota = 0, held = 0, epoch = 0;
        bool registered = false; // Administration mutex only.
    };
    struct State {
        detail::NativePaceClock clock;
        alignas(64) std::atomic<uint64_t> exact_clock{0};
        alignas(64) std::mutex mutex; // Registration, retirement and snapshots.
        std::atomic<size_t> writers{0};
        std::atomic<bool> configured{false};
        uint64_t granularity = 0; // Immutable after configured's release store.
        const bool native = detail::NativePaceClock::Available();
        std::vector<std::unique_ptr<Slot>> slots;
        std::vector<Slot*> free;
        Totals retired;
#if defined(AXIOM_TEST_PACER_HOOKS)
        void (*after_charge)(void*, void*) = nullptr;
        void* hook_context = nullptr;
#endif

        void Refund(uint64_t epoch, uint64_t unused) noexcept {
            if (unused == 0) return;
            auto before = clock.Read();
            while (before.epoch == epoch) {
                assert(before.clock >= unused);
                auto after = before;
                after.clock -= unused;
                if (clock.CompareExchange(before, after)) return;
            }
            // An idle reset already expired this generation's service.
        }
        // Administration mutex held; lock at most one writer at a time.
        void ResizeAllowances() {
            const uint64_t quota = granularity /
                std::max<size_t>(1, writers.load(std::memory_order_relaxed));
            for (const auto& slot : slots) {
                if (!slot->registered) continue;
                std::lock_guard<std::mutex> own(slot->refill_mutex);
                slot->quota = quota;
                uint64_t available = slot->remaining.load(std::memory_order_relaxed);
                while (available > quota) {
                    if (slot->remaining.compare_exchange_weak(available, quota,
                            std::memory_order_acq_rel, std::memory_order_relaxed)) {
                        Refund(slot->epoch, available - quota);
                        available = quota;
                        break;
                    }
                }
                slot->held = available;
            }
        }
        void Configure(uint64_t value) {
            if (!configured.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> admin(mutex);
                if (!configured.load(std::memory_order_relaxed)) {
                    granularity = value;
                    if (native && value != 0) ResizeAllowances();
                    configured.store(true, std::memory_order_release);
                }
            }
            if (granularity != value)
                throw std::invalid_argument("write pacer granularity changed");
        }
    };
public:
    class LocalState {
    public:
        ~LocalState() { Reset(); }
        LocalState() = default;
        LocalState(const LocalState&) = delete;
        LocalState& operator=(const LocalState&) = delete;
        void Source(bool tier) {
            auto& value = tier ? slot_->tier : slot_->queue;
            value.store(value.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        }
        void Record(uint64_t ns) {
            slot_->total_ns.store(slot_->total_ns.load(std::memory_order_relaxed) + ns,
                                  std::memory_order_relaxed);
            slot_->count.store(slot_->count.load(std::memory_order_relaxed) + 1,
                               std::memory_order_relaxed);
            if (ns > slot_->max_ns.load(std::memory_order_relaxed))
                slot_->max_ns.store(ns, std::memory_order_relaxed);
        }
    private:
        friend class BatchedWritePacer;
        std::shared_ptr<State> state_;
        Slot* slot_ = nullptr;
        void Reset() {
            if (!state_) return;
            {
                std::lock_guard<std::mutex> admin(state_->mutex);
                {
                    std::lock_guard<std::mutex> own(slot_->refill_mutex);
                    const uint64_t unused = slot_->remaining.exchange(0, std::memory_order_acq_rel);
                    if (state_->native && state_->granularity != 0)
                        state_->Refund(slot_->epoch, unused);
                    slot_->held = slot_->quota = 0;
                    slot_->registered = false;
                }
                auto& totals = state_->retired;
                totals.count += slot_->count.exchange(0);
                totals.total_ns += slot_->total_ns.exchange(0);
                totals.max_ns = std::max(totals.max_ns, slot_->max_ns.exchange(0));
                totals.queue += slot_->queue.exchange(0);
                totals.tier += slot_->tier.exchange(0);
                --state_->writers;
                if (state_->native && state_->granularity != 0) state_->ResizeAllowances();
                state_->free.push_back(slot_);
            }
            slot_ = nullptr;
            state_.reset();
        }
    };

    LocalState& Local() {
        thread_local LocalState local;
        return Acquire(local);
    }
    LocalState& Acquire(LocalState& local) {
        if (local.state_.get() != state_.get()) {
            local.Reset();
            std::lock_guard<std::mutex> admin(state_->mutex);
            Slot* slot;
            if (state_->free.empty()) {
                state_->free.reserve(state_->slots.size() + 1);
                state_->slots.push_back(std::make_unique<Slot>());
                slot = state_->slots.back().get();
            } else {
                slot = state_->free.back();
                state_->free.pop_back();
            }
            slot->registered = true;
            ++state_->writers;
            if (state_->configured.load(std::memory_order_relaxed) &&
                state_->native && state_->granularity != 0)
                state_->ResizeAllowances();
            // Existing allowances have shrunk before the new writer can run.
            local.state_ = state_;
            local.slot_ = slot;
        }
        return local;
    }

    uint64_t Reserve(LocalState& local, uint64_t now, uint64_t cost,
                     uint64_t granularity) {
        State& state = *state_;
        state.Configure(granularity);
        if (granularity == 0 || !state.native) {
            uint64_t before = state.exact_clock.load(std::memory_order_relaxed);
            for (;;) {
                const uint64_t start = std::max(now, before);
                const uint64_t end = start + std::min(cost, UINT64_MAX - start);
                if (state.exact_clock.compare_exchange_weak(before, end,
                        std::memory_order_acq_rel, std::memory_order_relaxed)) return start;
            }
        }
        Slot& slot = *local.slot_;
        // Both aligned words are read-only loads here. A reset changes them
        // atomically; reading the epoch first means a new epoch cannot be
        // paired with a clock older than that reset on x86's ordered loads.
        const uint64_t epoch = state.clock.ReadEpoch();
        uint64_t tail = state.clock.ReadClock();
        const uint64_t quota = granularity /
            std::max<size_t>(1, state.writers.load(std::memory_order_relaxed));
        if (cost == 0 || cost > quota) {
            // Large writes retain the existing single-word exact charge.
            // If the clock is stale, the pair reset below invalidates credit.
            while (tail >= now) {
                const uint64_t start = tail;
                const uint64_t end = start + std::min(cost, UINT64_MAX - start);
                if (state.clock.CompareClockExchange(tail, end))
                    return start > granularity ? start - granularity : 0;
            }
        }
        uint64_t available = slot.remaining.load(std::memory_order_relaxed);
        while (slot.epoch == epoch && tail >= now && available >= cost && cost != 0) {
            if (slot.remaining.compare_exchange_weak(available, available - cost,
                    std::memory_order_acq_rel, std::memory_order_relaxed))
                return Deadline(tail, cost, granularity);
        }

        // Only registration/retirement can contend for this writer's lock.
        // Other writers refill their own slots while this operation is paused.
        std::lock_guard<std::mutex> own(slot.refill_mutex);
        available = slot.remaining.load(std::memory_order_relaxed);
        auto before = state.clock.Read();
        uint64_t remaining = 0, extra = 0;
        detail::NativePaceClock::Value after;
        for (;;) {
            after = before;
            if (before.clock < now) after = {now, now};
            const uint64_t valid = slot.epoch == after.epoch ? available : 0;
            const uint64_t used = std::min(valid, cost);
            remaining = valid - used;
            const uint64_t room = slot.quota > remaining ? slot.quota - remaining : 0;
            const uint64_t desired_extra = cost == 0 ? 0 : room / cost * cost;
            const uint64_t charge = std::min(cost - used, UINT64_MAX - after.clock);
            extra = std::min(desired_extra, UINT64_MAX - after.clock - charge);
            after.clock += charge + extra;
            if (state.clock.CompareExchange(before, after)) break;
        }
#if defined(AXIOM_TEST_PACER_HOOKS)
        if (state.after_charge) state.after_charge(state.hook_context, &slot);
#endif
        slot.epoch = after.epoch;
        slot.remaining.store(remaining + extra, std::memory_order_release);
        slot.held = remaining + extra;
        return Deadline(after.clock, cost, granularity);
    }

    Totals Snapshot() const {
        std::lock_guard<std::mutex> admin(state_->mutex);
        Totals result = state_->retired;
        for (const auto& slot : state_->slots) {
            result.count += slot->count.load(std::memory_order_relaxed);
            result.total_ns += slot->total_ns.load(std::memory_order_relaxed);
            result.max_ns = std::max(result.max_ns, slot->max_ns.load(std::memory_order_relaxed));
            result.queue += slot->queue.load(std::memory_order_relaxed);
            result.tier += slot->tier.load(std::memory_order_relaxed);
        }
        return result;
    }
private:
    static uint64_t Deadline(uint64_t end, uint64_t cost, uint64_t granularity) {
        const uint64_t start = end > cost ? end - cost : 0;
        return start > granularity ? start - granularity : 0;
    }
    std::shared_ptr<State> state_ = std::make_shared<State>();
};
} // namespace axiom
