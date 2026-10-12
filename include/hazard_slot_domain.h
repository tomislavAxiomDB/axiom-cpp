#ifndef AXIOM_HAZARD_SLOT_DOMAIN_H
#define AXIOM_HAZARD_SLOT_DOMAIN_H

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

namespace axiom {

// Dynamically registered, cache-line-isolated hazard slots. A Lease registers
// once per thread/domain and thereafter Acquire() is lock-free. Slot storage is
// stable for the lifetime of the domain state, so a retirement snapshot can be
// scanned without holding the registry mutex.
//
// The ordering contract is announce-then-validate: a user acquires its Lease
// before loading the published pointer, stores that pointer in Slot::value, and
// then validates that it is still published. Retirement first unpublishes the
// pointer, then calls WaitFor(). Therefore a registrant absent from the snapshot
// cannot subsequently validate target, while every thread that could have
// validated target was already registered and is present in the snapshot.
template <typename T>
class HazardSlotDomain {
public:
    struct alignas(64) Slot {
        std::atomic<T*> value{nullptr};
        size_t ordinal = 0;
    };

private:
    struct State {
        Slot* Register() {
            std::lock_guard<std::mutex> lock(mutex);
            if (!free.empty()) {
                Slot* slot = free.back();
                free.pop_back();
                return slot;
            }
            auto slot = std::make_unique<Slot>();
            slot->ordinal = slots.size();
            Slot* raw = slot.get();
            slots.push_back(std::move(slot));
            return raw;
        }

        void Unregister(Slot* slot) {
            // Clear before publishing the slot to the free list. A retirement
            // scan that already captured the pointer can safely keep polling it.
            slot->value.store(nullptr, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex);
            free.push_back(slot);
        }

        std::vector<Slot*> Snapshot() const {
            std::lock_guard<std::mutex> lock(mutex);
            std::vector<Slot*> snapshot;
            snapshot.reserve(slots.size());
            for (const auto& slot : slots) snapshot.push_back(slot.get());
            return snapshot;
        }

        size_t SlotCount() const {
            std::lock_guard<std::mutex> lock(mutex);
            return slots.size();
        }

        mutable std::mutex mutex;
        std::vector<std::unique_ptr<Slot>> slots;
        std::vector<Slot*> free;
    };

public:
    class Lease {
    public:
        Lease() = default;
        ~Lease() { Reset(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&&) = delete;
        Lease& operator=(Lease&&) = delete;

    private:
        friend class HazardSlotDomain<T>;

        void Reset() {
            if (slot_) state_->Unregister(slot_);
            slot_ = nullptr;
            state_.reset();
        }

        // Keeping State alive makes a thread-local Lease safe even when its
        // Database is destroyed before the worker thread exits.
        std::shared_ptr<State> state_;
        Slot* slot_ = nullptr;
    };

    HazardSlotDomain() : state_(std::make_shared<State>()) {}

    HazardSlotDomain(const HazardSlotDomain&) = delete;
    HazardSlotDomain& operator=(const HazardSlotDomain&) = delete;

    Slot& Acquire(Lease& lease) const {
        if (lease.state_.get() != state_.get()) {
            lease.Reset();
            Slot* slot = state_->Register();
            lease.state_ = state_;
            lease.slot_ = slot;
        }
        return *lease.slot_;
    }

    void WaitFor(T* target) const {
        if (!target) return;
        const std::vector<Slot*> snapshot = state_->Snapshot();
        for (Slot* slot : snapshot) {
            while (slot->value.load(std::memory_order_acquire) == target) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            }
        }
    }

    size_t RegisteredSlotCount() const { return state_->SlotCount(); }

    // The target must first be unavailable for new validated selections, as
    // with WaitFor. Refuse registry contention or any outstanding holder.
    bool TryWaitFor(T* target) const {
        if (!target) return true;
        std::unique_lock<std::mutex> lock(state_->mutex, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        for (const auto& slot : state_->slots)
            if (slot->value.load(std::memory_order_acquire) == target) return false;
        return true;
    }

private:
    std::shared_ptr<State> state_;
};

}  // namespace axiom

#endif  // AXIOM_HAZARD_SLOT_DOMAIN_H
