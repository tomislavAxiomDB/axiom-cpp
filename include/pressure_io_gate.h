#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace axiom {

// Bound replenishment past unfinished work without treating current occupancy
// as device capacity. Units count transfers at the backing device's maximum
// request size, including each separate request in a wave. Neither one logical
// bulk operation nor every 4 KiB page is necessarily one device request.
//
// Each pipeline has an open cohort and a closed cohort. Admission joins the
// open cohort; completion returns that exact generation's credit. When the
// closed cohort drains, the open cohort is closed and the empty one is reused.
// Thus later completions cannot conceal an older unfinished operation, and
// later arrivals cannot extend an already closed cohort.
//
// An unfinished cohort permits peers to complete existing outstanding work
// plus a pressure-weighted share of its transfer work before replenishment waits.
// Higher pressure increases that allowance; it never removes protection for
// another positive-pressure pipeline. Otherwise continuously replenished reads
// can starve writes and the consolidation that reduces future read demand.
// No queue capacity is imposed, and later completions cannot retire the cohort.
class PressureIoGate {
public:
    enum Pipe : size_t { kCaller, kMergeRead, kMergeWrite, kFlush, kPipes };
    using Weights = std::array<long double, kPipes>;

    void Announce(Pipe p, uint64_t units) {
        pipes_[p].outstanding.fetch_add(units, std::memory_order_relaxed);
    }

    bool Fits(Pipe p, const Weights& weights, Pipe* blocker = nullptr) const {
        for (size_t v = 0; v < kPipes; ++v) {
            if (v == p || weights[v] <= 0) continue;
            const Pipeline& victim = pipes_[v];
            const uint64_t version = victim.version.load(std::memory_order_acquire);
            // A boundary is being published. Do not wait on its publisher.
            if (version & 1) continue;
            const uint64_t state = victim.state.load(std::memory_order_acquire);
            if (Count(state, 1 - Open(state)) == 0) continue;
            const uint64_t ref = victim.completed_at_boundary[p].load(std::memory_order_relaxed);
            const uint64_t queued = victim.outstanding_at_boundary[p].load(std::memory_order_relaxed);
            const uint64_t work = victim.work.load(std::memory_order_relaxed);
            const uint64_t completed = pipes_[p].completed.load(std::memory_order_relaxed);
            // Keep the snapshot loads before the closing version check on
            // weakly ordered machines as well as on x86.
            std::atomic_thread_fence(std::memory_order_acquire);
            if (victim.version.load(std::memory_order_relaxed) != version) continue;
            const long double allowance = static_cast<long double>(queued) +
                static_cast<long double>(work) * weights[p] / weights[v];
            // Unsigned subtraction also handles wrap of the cumulative counter.
            if (static_cast<long double>(completed - ref) > allowance) {
                if (blocker) *blocker = static_cast<Pipe>(v);
                return false;
            }
        }
        return true;
    }

    unsigned Admit(Pipe p, uint64_t units) {
        Pipeline& pipe = pipes_[p];
        pipe.admitted.fetch_add(units, std::memory_order_relaxed);
        uint64_t state = pipe.state.load(std::memory_order_relaxed);
        unsigned generation;
        do {
            generation = Open(state);
            // This is integer-representation overflow, not a configured queue
            // limit. No supported producer population can approach 2^31 I/Os.
            if (Count(state, generation) == kCountMask) std::abort();
        } while (!pipe.state.compare_exchange_weak(
            state, state + Increment(generation),
            std::memory_order_acq_rel, std::memory_order_relaxed));
        Refresh(p);
        return generation;
    }

    void Complete(Pipe p, unsigned generation, uint64_t requested_units,
                  uint64_t completed_units) {
        Pipeline& pipe = pipes_[p];
        pipe.completed.fetch_add(completed_units, std::memory_order_relaxed);
        pipe.admitted.fetch_sub(requested_units, std::memory_order_relaxed);
        pipe.outstanding.fetch_sub(requested_units, std::memory_order_relaxed);
        const uint64_t before = pipe.state.fetch_sub(
            Increment(generation), std::memory_order_acq_rel);
        if (Count(before, generation) == 0) std::abort();
        Refresh(p);
    }

    uint64_t Outstanding(Pipe p) const {
        return pipes_[p].outstanding.load(std::memory_order_relaxed);
    }
    uint64_t Admitted(Pipe p) const {
        return pipes_[p].admitted.load(std::memory_order_relaxed);
    }

private:
    // Two counts and their open-generation bit share one atomic word, so a
    // racing admission can never join a cohort after it has been closed.
    static constexpr unsigned kCountBits = 31;
    static constexpr uint64_t kCountMask = (uint64_t{1} << kCountBits) - 1;
    static constexpr uint64_t kOpenBit = uint64_t{1} << (2 * kCountBits);
    static unsigned Open(uint64_t state) { return (state & kOpenBit) != 0; }
    static uint64_t Increment(unsigned generation) {
        return uint64_t{1} << (generation * kCountBits);
    }
    static uint64_t Count(uint64_t state, unsigned generation) {
        return (state >> (generation * kCountBits)) & kCountMask;
    }

    struct alignas(64) Pipeline {
        std::atomic<uint64_t> state{0};
        std::atomic<uint64_t> outstanding{0};
        std::atomic<uint64_t> admitted{0};
        std::atomic<uint64_t> completed{0};
        std::atomic_flag publishing = ATOMIC_FLAG_INIT;
        std::atomic<uint64_t> version{0};
        std::atomic<uint64_t> work{0};
        std::array<std::atomic<uint64_t>, kPipes> completed_at_boundary{};
        std::array<std::atomic<uint64_t>, kPipes> outstanding_at_boundary{};
    };

    void Refresh(Pipe p) {
        Pipeline& pipe = pipes_[p];
        const auto ready = [](uint64_t state) {
            return Count(state, 1 - Open(state)) == 0 &&
                   Count(state, Open(state)) != 0;
        };
        for (;;) {
            if (!ready(pipe.state.load(std::memory_order_acquire)) ||
                pipe.publishing.test_and_set(std::memory_order_acquire))
                return;
            if (ready(pipe.state.load(std::memory_order_acquire))) {
                pipe.version.fetch_add(1, std::memory_order_acq_rel);
                pipe.work.store(pipe.admitted.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
                for (size_t q = 0; q < kPipes; ++q) {
                    pipe.completed_at_boundary[q].store(
                        pipes_[q].completed.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
                    pipe.outstanding_at_boundary[q].store(
                        pipes_[q].outstanding.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
                }
                // Only this publisher can change the open bit. Other operations
                // may change counts, including draining the open cohort entirely.
                // Closing an empty cohort is harmless and cannot impede admission.
                pipe.state.fetch_xor(kOpenBit, std::memory_order_acq_rel);
                pipe.version.fetch_add(1, std::memory_order_release);
            }
            pipe.publishing.clear(std::memory_order_release);
            // A completion may have drained the newly closed cohort while
            // publishing was held. Recheck after releasing it; that completion
            // need not be followed by any further operation on this pipeline.
        }
    }

    std::array<Pipeline, kPipes> pipes_{};
};

}  // namespace axiom
