#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {

// One reusable slot per concurrent writer, independent of the number of keys
// or outstanding sequence numbers. This domain tracks reclamation coverage;
// ordinary completion is not a write-publication barrier. A finished Put/Delete
// must not wait for unrelated unfinished writes. A prepared batch can briefly
// fence later reservations while publishing its complete image. The registry
// survives thread-local leases,
// including a lease reused after a Database was destroyed.
class WriteSequenceDomain {
    static constexpr uint64_t kPublishing = uint64_t{1} << 63;
    static constexpr uint64_t kSequenceMask = ~kPublishing;
    struct alignas(64) Slot { std::atomic<uint64_t> first{UINT64_MAX}; };
    struct State {
        std::mutex mutex;
        std::mutex publication_mutex;
        std::atomic<uint64_t> publication_first{0};
        std::vector<std::unique_ptr<Slot>> slots;
        std::vector<Slot*> free;

        uint64_t CompletedBefore(const std::atomic<uint64_t>& clock) {
            uint64_t boundary = clock.load(std::memory_order_seq_cst) & kSequenceMask;
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& slot : slots)
                boundary = std::min(boundary, slot->first.load(std::memory_order_seq_cst));
            return boundary;
        }

        Slot* Register() {
            std::lock_guard<std::mutex> lock(mutex);
            if (!free.empty()) {
                Slot* slot = free.back();
                free.pop_back();
                return slot;
            }
            slots.push_back(std::make_unique<Slot>());
            return slots.back().get();
        }
        void Release(Slot* slot) {
            slot->first.store(UINT64_MAX, std::memory_order_seq_cst);
            std::lock_guard<std::mutex> lock(mutex);
            free.push_back(slot);
        }
    };

public:
    class Lease {
    public:
        Lease() = default;
        ~Lease() { Reset(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
    private:
        friend class WriteSequenceDomain;
        void Reset() {
            if (slot_) state_->Release(slot_);
            slot_ = nullptr;
            state_.reset();
        }
        std::shared_ptr<State> state_;
        Slot* slot_ = nullptr;
    };

    class Reservation {
    public:
        Reservation(Slot& slot, std::atomic<uint64_t>& clock, uint64_t count,
                    State& state, bool publishing = false, bool no_wait = false)
            : slot_(slot) {
            // Announce BEFORE reserving. The SC order also includes the
            // observer's clock load: a writer absent from that observation
            // can reserve only sequences at or above its captured boundary.
            uint64_t idle = UINT64_MAX;
            if (!slot_.first.compare_exchange_strong(
                    idle, 0, std::memory_order_seq_cst))
                throw std::logic_error("nested write sequence reservation");
            if (publishing) {
                // The caller owns publication_mutex. Ordinary reservations
                // may advance the low bits, so reserve the entire batch and
                // mark its publication interval with the same atomic CAS.
                uint64_t before = clock.load(std::memory_order_seq_cst);
                for (;;) {
                    if ((before & kPublishing) || count > kSequenceMask - before) {
                        slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
                        throw std::overflow_error("invalid batch sequence reservation");
                    }
                    if (clock.compare_exchange_weak(before,
                            (before + count) | kPublishing, std::memory_order_seq_cst))
                        break;
                }
                first_ = before;
                publishing_clock_ = &clock;
                state.publication_first.store(first_, std::memory_order_seq_cst);
            } else if (no_wait) {
                uint64_t before = clock.load(std::memory_order_seq_cst);
                if ((before & kPublishing) || count > kSequenceMask - before ||
                    !clock.compare_exchange_strong(before, before + count,
                                                    std::memory_order_seq_cst)) {
                    slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
                    finished_ = true;
                    return;
                }
                first_ = before;
            } else {
                const uint64_t before = clock.fetch_add(count, std::memory_order_seq_cst);
                first_ = before & kSequenceMask;
                if (before & kPublishing) {
                    slot_.first.store(first_, std::memory_order_seq_cst);
                    // Only an earlier prepared batch is a dependency. If a
                    // subsequent batch has started before we are scheduled,
                    // its first sequence is above ours and must not extend
                    // this wait. No older point writer is waited on here.
                    while ((clock.load(std::memory_order_seq_cst) & kPublishing) &&
                           state.publication_first.load(std::memory_order_seq_cst) <= first_)
                        std::this_thread::yield();
                }
            }
            end_ = first_ + count;
            slot_.first.store(first_, std::memory_order_seq_cst);
        }
        ~Reservation() { Complete(); }
        void Complete() {
            if (finished_) return;
            if (publishing_clock_) {
                // The caller has exposed its complete prepared image. Preserve
                // later reservations that advanced the clock during publication.
                publishing_clock_->fetch_and(kSequenceMask, std::memory_order_seq_cst);
                publishing_clock_ = nullptr;
            }
            // All memtable publication precedes clearing the reservation.
            slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
            finished_ = true;
        }
        Reservation(const Reservation&) = delete;
        Reservation& operator=(const Reservation&) = delete;
        uint64_t first() const { return first_; }
        uint64_t end() const { return end_; }
        bool valid() const { return end_ > first_; }
    private:
        Slot& slot_;
        std::atomic<uint64_t>* publishing_clock_ = nullptr;
        uint64_t first_ = 0;
        uint64_t end_ = 0;
        bool finished_ = false;
    };

    class Publication {
    public:
        Publication(const Publication&) = delete;
        Publication& operator=(const Publication&) = delete;
        uint64_t first() const { return reservation_.first(); }
        uint64_t end() const { return reservation_.end(); }
        // Call only after the complete batch is readable. Destruction also
        // releases the fence for a failed, still-private publication attempt.
        void Publish() {
            reservation_.Complete();
            if (lock_.owns_lock()) lock_.unlock();
        }
    private:
        friend class WriteSequenceDomain;
        Publication(State& state, Slot& slot, std::atomic<uint64_t>& clock,
                    uint64_t count)
            : lock_(state.publication_mutex),
              reservation_(slot, clock, count, state, true) {}
        // Reverse destruction clears the clock bit before releasing the mutex.
        std::unique_lock<std::mutex> lock_;
        Reservation reservation_;
    };

    // A snapshot is the one operation which must wait for earlier writers.
    // Its zero-length reservation consumes no sequence, fences later writers,
    // and protects retention until the caller has registered the read bound.
    class SnapshotBoundary {
    public:
        SnapshotBoundary(const SnapshotBoundary&) = delete;
        SnapshotBoundary& operator=(const SnapshotBoundary&) = delete;
        uint64_t read_before() const { return reservation_.first(); }
        bool ready() const { return lock_.owns_lock(); }
        void Release() {
            reservation_.Complete();
            if (lock_.owns_lock()) lock_.unlock();
        }
    private:
        friend class WriteSequenceDomain;
        SnapshotBoundary(State& state, Slot& slot, std::atomic<uint64_t>& clock,
                         bool wait_for_older = true)
            : lock_(state.publication_mutex), reservation_(slot, clock, 0, state, true) {
            while (state.CompletedBefore(clock) < read_before()) {
                if (!wait_for_older) { Release(); break; }
                std::this_thread::yield();
            }
        }
        std::unique_lock<std::mutex> lock_;
        Reservation reservation_;
    };

    Reservation Reserve(std::atomic<uint64_t>& clock, Lease& lease,
                        uint64_t count = 1) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid sequence reservation size");
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, count, *state_);
    }

    Reservation TryReserve(std::atomic<uint64_t>& clock, Lease& lease) const {
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, 1, *state_, false, true);
    }

    // Preparation and every fallible/waiting admission step must precede this
    // call. Between this call and Publish(), install only prepared records or
    // ownership metadata: no allocation, payload copying, I/O or writer waits.
    Publication BeginPublication(std::atomic<uint64_t>& clock, Lease& lease,
                                 uint64_t count) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid publication size");
        PrepareLease(lease);
        return Publication(*state_, *lease.slot_, clock, count);
    }

    // Call without storage/admission locks needed by an earlier writer. The
    // Database must exclude batch preparation before entering: a batch may
    // hold its active-set lock while waiting for the publication mutex.
    // Register the snapshot with retention before releasing this fence.
    SnapshotBoundary BeginSnapshotBoundary(std::atomic<uint64_t>& clock,
                                           Lease& lease) const {
        PrepareLease(lease);
        return SnapshotBoundary(*state_, *lease.slot_, clock);
    }

    // Acquires the short publication mutex, but never waits for an older
    // reservation. An older writer may need a shard held by a private batch
    // whose publication needs this fence. Release before falling back to an
    // ownership/drain path; ready()==false owns neither fence nor writer slot.
    SnapshotBoundary BeginSnapshotBoundaryIfReady(std::atomic<uint64_t>& clock,
                                                  Lease& lease) const {
        PrepareLease(lease);
        return SnapshotBoundary(*state_, *lease.slot_, clock, false);
    }

    // Every write below this exclusive boundary has finished publication.
    // Call before capturing memtables/runs, so a completing writer is present
    // either in its reservation or in the subsequently captured storage view.
    uint64_t CompletedBefore(const std::atomic<uint64_t>& clock) const {
        return state_->CompletedBefore(clock);
    }

private:
    void PrepareLease(Lease& lease) const {
        if (lease.state_.get() != state_.get()) {
            lease.Reset();
            // Registration can allocate. Publish the new state only after
            // success so a failed attempt cannot leave a reusable null slot.
            Slot* slot = state_->Register();
            lease.state_ = state_;
            lease.slot_ = slot;
        }
    }
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

}  // namespace axiom
