#pragma once

#include <time.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace axiom {

// Where the callers of this database spend their time, measured inside the
// engine without touching the harness. For each caller thread, the interval
// between leaving one public call and entering the next is split into the
// thread's own CPU time (adapter/harness work) and the remainder, during which
// the thread was not running: waiting for a request to arrive, or blocked.
// Under overload a worker takes its next queued request at once, so that idle
// remainder vanishes; with spare capacity, workers wait between requests.
//
// The pressure scheduler consumes only the exact active-caller gauge. Its
// ready-request admission does not use caller idle time, so that mode needs no
// clock readings. The older rate/share scheduler also consumes the timed
// inside/outside split. Select that requirement once, at construction; there
// is no sampling or runtime change in what an interval measures.
// Memory is a fixed slot array per database, independent of item count.
class CallerSlack {
public:
    explicit CallerSlack(bool measure_time = true) : measure_time_(measure_time) {}
    bool MeasuresTime() const { return measure_time_; }

    struct Totals {
        uint64_t calls = 0;
        uint64_t active = 0;           // callers inside an outermost call now
        uint64_t inside_ns = 0;        // wall time inside outermost calls
        uint64_t outside_ns = 0;       // wall time between consecutive calls
        uint64_t outside_cpu_ns = 0;   // caller CPU time in those intervals
    };

    class Scope {
    public:
        Scope() = default;
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        // Scopes are thread-affine, including moves. Relink the final address
        // so moving an outer scope cannot strand a nested database's frame.
        Scope(Scope&& other) noexcept
            : owner_(other.owner_), older_(other.older_), newer_(other.newer_),
              slot_(other.slot_), outermost_(other.outermost_), enter_wall_(other.enter_wall_) {
            if (owner_) {
                if (older_) older_->newer_ = this;
                if (newer_) newer_->older_ = this;
                else ActiveScope() = this;
            }
            other.owner_ = nullptr;
        }
        Scope& operator=(Scope&&) = delete;
        ~Scope() { if (owner_) owner_->Exit(*this); }
    private:
        friend class CallerSlack;
        explicit Scope(CallerSlack* owner) : owner_(owner) { owner_->EnterScope(*this); }
        CallerSlack* owner_ = nullptr;
        Scope* older_ = nullptr;
        Scope* newer_ = nullptr;
        uint32_t slot_ = 0;
        bool outermost_ = false;
        uint64_t enter_wall_ = 0;
    };

    // Guaranteed copy elision links the scope at its final address. The live
    // chain is funded entirely by callers' scopes; no per-thread owner map or
    // allocation is needed, regardless of cross-database nesting depth.
    Scope Enter() { return Scope{this}; }

    Totals Sum() const {
        Totals t;
        for (const Slot& slot : slots_) {
            t.calls += slot.calls.load(std::memory_order_relaxed);
            const int64_t active = slot.active.load(std::memory_order_relaxed);
            if (active > 0) t.active += static_cast<uint64_t>(active);
            t.inside_ns += slot.inside_ns.load(std::memory_order_relaxed);
            t.outside_ns += slot.outside_ns.load(std::memory_order_relaxed);
            t.outside_cpu_ns += slot.outside_cpu_ns.load(std::memory_order_relaxed);
        }
        return t;
    }

private:
    static constexpr size_t kSlots = 128;
    struct alignas(64) Slot {
        std::atomic<uint64_t> calls{0}, inside_ns{0}, outside_ns{0}, outside_cpu_ns{0};
        // Signed per-slot gauge: a thread may enter on one slot only, so the
        // sum is exact even though one slot can be shared by several threads.
        std::atomic<int64_t> active{0};
    };
    struct CompletedCall {
        uint64_t owner = 0;            // database instance id, never reused
        uint32_t slot = 0;
        uint64_t exit_wall = 0, exit_cpu = 0;
    };

    static Scope*& ActiveScope() {
        thread_local Scope* head = nullptr;
        return head;
    }
    static CompletedCall& LastCall() {
        // Preserve consecutive-call idle timing without an unbounded history
        // per database. Another owner's completion replaces this cache only;
        // it can never replace a live scope's counter or timing ownership.
        thread_local CompletedCall last;
        return last;
    }
    void EnterScope(Scope& scope) {
        scope.older_ = ActiveScope();
        Scope* same = scope.older_;
        // Same-database nesting checks only the head. A/B/A searches the
        // already-live frames and counts this thread once for each owner.
        while (same && same->owner_ != this) same = same->older_;
        if (same) {
            scope.slot_ = same->slot_;
        } else {
            const CompletedCall& last = LastCall();
            scope.slot_ = last.owner == id_ ? last.slot
                : next_slot_.fetch_add(1, std::memory_order_relaxed) % kSlots;
            scope.outermost_ = true;
            Slot& slot = slots_[scope.slot_];
            slot.active.fetch_add(1, std::memory_order_relaxed);
            if (measure_time_) {
                const uint64_t wall = MonotonicNs(), cpu = ThreadCpuNs();
                if (last.owner == id_ && last.exit_wall != 0 &&
                    wall >= last.exit_wall && cpu >= last.exit_cpu) {
                    slot.outside_ns.fetch_add(wall - last.exit_wall, std::memory_order_relaxed);
                    slot.outside_cpu_ns.fetch_add(cpu - last.exit_cpu, std::memory_order_relaxed);
                }
                scope.enter_wall_ = wall;
            }
        }
        if (scope.older_) scope.older_->newer_ = &scope;
        ActiveScope() = &scope;
    }
    void Exit(Scope& scope) {
        if (scope.older_) scope.older_->newer_ = scope.newer_;
        if (scope.newer_) scope.newer_->older_ = scope.older_;
        else ActiveScope() = scope.older_;
        if (!scope.outermost_) return;
        // A moved/optional outer scope may die before its nested scopes. Keep
        // the original interval and active charge until the last one leaves.
        for (Scope* remaining = ActiveScope(); remaining; remaining = remaining->older_) {
            if (remaining->owner_ == this) {
                remaining->outermost_ = true;
                remaining->enter_wall_ = scope.enter_wall_;
                return;
            }
        }
        Slot& slot = slots_[scope.slot_];
        const uint64_t wall = measure_time_ ? MonotonicNs() : 0;
        const uint64_t cpu = measure_time_ ? ThreadCpuNs() : 0;
        slot.active.fetch_sub(1, std::memory_order_relaxed);
        slot.calls.fetch_add(1, std::memory_order_relaxed);
        if (measure_time_ && wall >= scope.enter_wall_)
            slot.inside_ns.fetch_add(wall - scope.enter_wall_, std::memory_order_relaxed);
        LastCall() = {id_, scope.slot_, wall, cpu};
    }
    static uint64_t MonotonicNs() {
        timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
    }
    static uint64_t ThreadCpuNs() {
        timespec ts{};
        ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
    }

    static uint64_t NextId() {
        static std::atomic<uint64_t> next{1};
        return next.fetch_add(1, std::memory_order_relaxed);
    }
    const bool measure_time_;
    const uint64_t id_ = NextId();
    std::array<Slot, kSlots> slots_{};
    std::atomic<uint32_t> next_slot_{0};
};

} // namespace axiom
