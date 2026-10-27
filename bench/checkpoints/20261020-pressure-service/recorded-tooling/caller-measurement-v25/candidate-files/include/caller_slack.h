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
        Scope(CallerSlack* owner, bool outermost) : owner_(owner), outermost_(outermost) {}
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        Scope(Scope&& other) noexcept : owner_(other.owner_), outermost_(other.outermost_) {
            other.owner_ = nullptr;
        }
        Scope& operator=(Scope&&) = delete;
        ~Scope() { if (owner_) owner_->Exit(outermost_); }
    private:
        CallerSlack* owner_ = nullptr;
        bool outermost_ = false;
    };

    Scope Enter() {
        ThreadState& s = State();
        if (s.depth++ != 0) return Scope{this, false};
        Slot& slot = slots_[s.slot];
        slot.active.fetch_add(1, std::memory_order_relaxed);
        if (!measure_time_) return Scope{this, true};
        const uint64_t wall = MonotonicNs(), cpu = ThreadCpuNs();
        if (s.exit_wall != 0 && wall >= s.exit_wall && cpu >= s.exit_cpu) {
            slot.outside_ns.fetch_add(wall - s.exit_wall, std::memory_order_relaxed);
            slot.outside_cpu_ns.fetch_add(cpu - s.exit_cpu, std::memory_order_relaxed);
        }
        s.enter_wall = wall;
        return Scope{this, true};
    }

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
    struct ThreadState {
        uint64_t owner = 0;            // database instance id, never reused
        uint32_t depth = 0;
        uint32_t slot = 0;
        uint64_t enter_wall = 0, exit_wall = 0, exit_cpu = 0;
    };

    ThreadState& State() {
        thread_local ThreadState s;
        if (s.owner != id_) {
            // First call on this thread for this database (or a different
            // database instance): no previous exit to measure from.
            s = ThreadState{};
            s.owner = id_;
            s.slot = next_slot_.fetch_add(1, std::memory_order_relaxed) % kSlots;
        }
        return s;
    }
    void Exit(bool outermost) {
        ThreadState& s = State();
        if (s.depth != 0) --s.depth;
        if (!outermost) return;
        Slot& slot = slots_[s.slot];
        if (!measure_time_) {
            slot.active.fetch_sub(1, std::memory_order_relaxed);
            slot.calls.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const uint64_t wall = MonotonicNs(), cpu = ThreadCpuNs();
        slot.active.fetch_sub(1, std::memory_order_relaxed);
        slot.calls.fetch_add(1, std::memory_order_relaxed);
        if (wall >= s.enter_wall)
            slot.inside_ns.fetch_add(wall - s.enter_wall, std::memory_order_relaxed);
        s.exit_wall = wall;
        s.exit_cpu = cpu;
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
