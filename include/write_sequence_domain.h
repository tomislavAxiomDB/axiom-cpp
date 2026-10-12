#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <condition_variable>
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
    // The high bit in a live slot identifies an already prepared image. Its
    // owner needs no snapshot/publication fence to finish. Idle is distinct:
    // prepared reservations reject overflow before consuming the clock, so
    // their first sequence can never equal kSequenceMask.
    struct alignas(64) Slot {
        std::atomic<uint64_t> first{UINT64_MAX};
        // Read cuts pin reclamation but publish no image. They must not be
        // predecessors in another cut's writer-completion dependency chain.
        std::atomic<bool> read_boundary{false};
    };
    static_assert(sizeof(Slot) == alignof(Slot), "sequence slot grew beyond one cache line");
    struct State {
        std::mutex mutex;
        std::mutex publication_mutex;
        std::atomic<uint64_t> publication_first{0};
        std::vector<std::unique_ptr<Slot>> slots;
        std::vector<Slot*> free;

        std::mutex fence_wait_mutex;
        std::condition_variable fence_changed;
        std::atomic<size_t> fence_waiters{0};

        void WaitForFence(const std::atomic<uint64_t>& clock, uint64_t first) {
            std::unique_lock<std::mutex> lock(fence_wait_mutex);
            struct Waiting {
                std::atomic<size_t>& count;
                explicit Waiting(std::atomic<size_t>& n) : count(n) {
                    count.fetch_add(1, std::memory_order_seq_cst);
                }
                ~Waiting() { count.fetch_sub(1, std::memory_order_seq_cst); }
            } waiting(fence_waiters);
            fence_changed.wait(lock, [&] {
                return !(clock.load(std::memory_order_seq_cst) & kPublishing) ||
                       publication_first.load(std::memory_order_seq_cst) > first;
            });
        }

        void NotifyFence() noexcept {
            // Pair notification with the waiter's predicate check. The SC
            // counter permits an empty-waiter fast path without losing a wake.
            // The mutex guards only that handshake, never storage or I/O.
            if (fence_waiters.load(std::memory_order_seq_cst) != 0) {
                std::lock_guard<std::mutex> lock(fence_wait_mutex);
                fence_changed.notify_all();
            }
        }

        uint64_t CompletedBefore(const std::atomic<uint64_t>& clock) {
            uint64_t boundary = clock.load(std::memory_order_seq_cst) & kSequenceMask;
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& slot : slots) {
                const auto first = slot->first.load(std::memory_order_seq_cst);
                if (first != UINT64_MAX) boundary = std::min(boundary, first & kSequenceMask);
            }
            return boundary;
        }

        bool WaitBefore(uint64_t before, bool prepared_only) {
            for (;;) {
                bool pending = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    for (const auto& slot : slots) {
                        const auto first = slot->first.load(std::memory_order_seq_cst);
                        if (first == UINT64_MAX || (first & kSequenceMask) >= before ||
                            slot->read_boundary.load(std::memory_order_seq_cst)) continue;
                        // An unprepared owner may need a shard held by a batch
                        // waiting on this fence. Release before draining it.
                        if (prepared_only && !(first & kPublishing)) return false;
                        pending = true;
                    }
                }
                if (!pending) return true;
                std::this_thread::yield();
            }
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
                    State& state, bool publishing = false, bool no_wait = false,
                    bool prepared = false)
            : slot_(slot), prepared_(prepared) {
            // Announce BEFORE reserving. The SC order also includes the
            // observer's clock load: a writer absent from that observation
            // can reserve only sequences at or above its captured boundary.
            uint64_t idle = UINT64_MAX;
            if (!slot_.first.compare_exchange_strong(
                    idle, prepared_ ? kPublishing : 0, std::memory_order_seq_cst))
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
                publishing_state_ = &state;
                state.publication_first.store(first_, std::memory_order_seq_cst);
                // A waiter for an earlier fence may not have run before this
                // later fence started. Wake it when the new first is known,
                // before draining earlier intervals; it must not sleep behind
                // a snapshot that needs that same interval to complete.
                state.NotifyFence();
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
            } else if (prepared_) {
                uint64_t before = clock.load(std::memory_order_seq_cst);
                for (;;) {
                    if (count > kSequenceMask - (before & kSequenceMask)) {
                        slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
                        throw std::overflow_error("invalid prepared sequence reservation");
                    }
                    if (clock.compare_exchange_weak(before, before + count,
                                                    std::memory_order_seq_cst)) break;
                }
                first_ = before & kSequenceMask;
                if (before & kPublishing) {
                    // A snapshot can exclude this later interval while it is
                    // fenced. Announce the actual first before waiting, just
                    // as ordinary writers do; an earlier prepared interval
                    // never needs the later snapshot fence to finish.
                    slot_.first.store(first_ | kPublishing, std::memory_order_seq_cst);
                    AwaitFence(state, clock);
                }
            } else {
                const uint64_t before = clock.fetch_add(count, std::memory_order_seq_cst);
                first_ = before & kSequenceMask;
                if (before & kPublishing) {
                    slot_.first.store(first_, std::memory_order_seq_cst);
                    // Only an earlier prepared batch is a dependency. If a
                    // subsequent batch has started before we are scheduled,
                    // its first sequence is above ours and must not extend
                    // this wait. No older point writer is waited on here.
                    AwaitFence(state, clock);
                }
            }
            end_ = first_ + count;
            slot_.first.store(first_ | (prepared_ ? kPublishing : 0), std::memory_order_seq_cst);
        }
        ~Reservation() { Complete(); }
        void Complete() {
            if (finished_) return;
            if (publishing_clock_) {
                // The caller has exposed its complete prepared image. Preserve
                // later reservations that advanced the clock during publication.
                publishing_clock_->fetch_and(kSequenceMask, std::memory_order_seq_cst);
                publishing_clock_ = nullptr;
                publishing_state_->NotifyFence();
                publishing_state_ = nullptr;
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
        void AwaitFence(State& state, const std::atomic<uint64_t>& clock) {
            try { state.WaitForFence(clock, first_); }
            catch (...) {
                // The interval stays private if waiting cannot start/continue.
                // No constructor destructor will run to clear its writer slot.
                slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
                finished_ = true;
                throw;
            }
        }
        Slot& slot_;
        State* publishing_state_ = nullptr;
        std::atomic<uint64_t>* publishing_clock_ = nullptr;
        uint64_t first_ = 0;
        uint64_t end_ = 0;
        bool finished_ = false;
        bool prepared_ = false;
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
            if (!state.WaitBefore(read_before(), !wait_for_older)) Release();
        }
        std::unique_lock<std::mutex> lock_;
        Reservation reservation_;
    };

    // An already history-protected storage owner can preserve a read cut
    // without fencing newer publications. Announce before observing the clock,
    // retain that cut until registration, and drain earlier images without
    // holding publication, admission or storage ownership. The caller must
    // verify its protected owner stayed current across capture before using it.
    class ReadBoundary {
    public:
        ReadBoundary(const ReadBoundary&) = delete;
        ReadBoundary& operator=(const ReadBoundary&) = delete;
        ~ReadBoundary() { Release(); }
        uint64_t read_before() const { return first_; }
        void WaitForEarlier() { state_.WaitBefore(first_, false); }
        void Release() {
            if (released_) return;
            slot_.first.store(UINT64_MAX, std::memory_order_seq_cst);
            // Clear before this lease can announce a subsequent writer. A
            // drain that saw that writer's first must also see its writer role.
            slot_.read_boundary.store(false, std::memory_order_seq_cst);
            released_ = true;
        }
    private:
        friend class WriteSequenceDomain;
        ReadBoundary(State& state, Slot& slot, const std::atomic<uint64_t>& clock)
            : state_(state), slot_(slot) {
            uint64_t idle = UINT64_MAX;
            if (!slot_.first.compare_exchange_strong(idle, kPublishing,
                                                     std::memory_order_seq_cst))
                throw std::logic_error("nested snapshot sequence reservation");
            // Mark only after the idle CAS succeeds: a rejected nested reader
            // must never change an active writer's role. The temporary zero
            // still conservatively protects retention before clock capture.
            slot_.read_boundary.store(true, std::memory_order_seq_cst);
            first_ = clock.load(std::memory_order_seq_cst) & kSequenceMask;
            // A cut needs no later publication fence to finish. Any unfinished
            // unprepared predecessor is also visible in the same slot scan.
            slot_.first.store(first_ | kPublishing, std::memory_order_seq_cst);
        }
        State& state_;
        Slot& slot_;
        uint64_t first_ = 0;
        bool released_ = false;
    };

    static bool IsCurrentReadBoundary(const std::atomic<uint64_t>& clock,
                                      uint64_t read_before) {
        return (clock.load(std::memory_order_seq_cst) & kSequenceMask) == read_before;
    }

    ReadBoundary CaptureReadBoundary(const std::atomic<uint64_t>& clock,
                                     Lease& lease) const {
        PrepareLease(lease);
        return ReadBoundary(*state_, *lease.slot_, clock);
    }

    Reservation Reserve(std::atomic<uint64_t>& clock, Lease& lease,
                        uint64_t count = 1) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid sequence reservation size");
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, count, *state_);
    }

    Reservation TryReserve(std::atomic<uint64_t>& clock, Lease& lease,
                           uint64_t count = 1) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid sequence reservation size");
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, count, *state_, false, true);
    }

    // Call only after every allocation/admission/shard dependency is resolved.
    // The image must finish without acquiring the publication/snapshot fence.
    Reservation ReservePrepared(std::atomic<uint64_t>& clock, Lease& lease,
                                uint64_t count) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid prepared reservation size");
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, count, *state_, false, false, true);
    }

    Reservation TryReservePrepared(std::atomic<uint64_t>& clock, Lease& lease,
                                   uint64_t count) const {
        if (count == 0 || count > kSequenceMask)
            throw std::invalid_argument("invalid prepared reservation size");
        PrepareLease(lease);
        return Reservation(*lease.slot_, clock, count, *state_, false, true, true);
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

    // Drain only already prepared images under the short fence. Unprepared
    // writers may need a shard held by a private batch needing this fence;
    // release before their ownership/drain fallback. A failed attempt owns
    // neither the fence nor a writer slot.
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
