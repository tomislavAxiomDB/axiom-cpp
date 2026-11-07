#ifndef AXIOM_HAZARD_SNAPSHOT_H
#define AXIOM_HAZARD_SNAPSHOT_H

#include <algorithm>
#include <atomic>
#include <cassert>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace axiom {

// Immutable publication with per-reader hazard slots. Writers are externally
// serialized. A registered reader of the current view writes only its own
// cache line; it takes no publication/registry mutex or shared owner counter.
// A reader crossing publication clears its hazard first, then collects retired
// views under a separate retirement mutex. This rare reclamation path prevents
// physical leases from waiting for an unrelated future publication.
//
// Pointer publication, hazard announcement, validation and reclamation scans
// are sequentially consistent. Thus either the scan observes an announcement
// or the reader's validation observes replacement and retries before touching
// the object. Registration precedes the first pointer load; a new registrant
// absent from a reclamation scan cannot validate the withdrawn publication.
template<class T>
class HazardSnapshot {
    struct alignas(64) Slot { std::atomic<const T*> value{nullptr}; };
    struct State {
        std::mutex mutex;
        std::vector<std::unique_ptr<Slot>> slots;
        std::vector<Slot*> free;
        Slot* Register() {
            std::lock_guard<std::mutex> lock(mutex);
            if (!free.empty()) { auto* p = free.back(); free.pop_back(); return p; }
            free.reserve(slots.size() + 1); // Slot release must not allocate.
            auto p = std::make_unique<Slot>(); auto* raw = p.get();
            slots.push_back(std::move(p)); return raw;
        }
        void Release(Slot* slot) {
            slot->value.store(nullptr, std::memory_order_seq_cst);
            std::lock_guard<std::mutex> lock(mutex);
            free.push_back(slot);
        }
        std::vector<const T*> Pinned() {
            std::lock_guard<std::mutex> lock(mutex);
            std::vector<const T*> pinned; pinned.reserve(slots.size());
            for (const auto& slot : slots)
                if (auto* p = slot->value.load(std::memory_order_seq_cst)) pinned.push_back(p);
            return pinned;
        }
    };
public:
    class Lease {
    public:
        Lease() = default;
        ~Lease() { if (slot_) state_->Release(slot_); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
    private:
        friend class HazardSnapshot;
        std::shared_ptr<State> state_;
        Slot* slot_ = nullptr;
        bool active_ = false;
    };
    class Guard {
    public:
        Guard(const HazardSnapshot& domain, Lease& cached) : domain_(&domain) {
            // Nested calls must not overwrite an outer call's hazard. Normal
            // database paths register once; only actual recursion needs a
            // second registration, independently of the outer publication.
            if (cached.active_) { nested_ = std::make_unique<Lease>(); lease_ = nested_.get(); }
            else lease_ = &cached;
            if (lease_->state_.get() != domain.state_.get()) {
                if (lease_->slot_) lease_->state_->Release(lease_->slot_);
                lease_->slot_ = nullptr;
                lease_->state_ = domain.state_;
                lease_->slot_ = lease_->state_->Register();
            }
            lease_->active_ = true;
            Refresh();
        }
        ~Guard() { Reset(); }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        const T* get() const { return view_; }
        const T& operator*() const { return *view_; }
        const T* operator->() const { return view_; }
        // Validate after reading a separately published routing structure.
        // A changed metadata view requires rerouting before taking run leases.
        bool Current() const {
            return domain_->current_.load(std::memory_order_seq_cst) == view_;
        }
        void Refresh() {
            if (!lease_) throw std::logic_error("refresh of released publication guard");
            const auto* previous = view_;
            do {
                view_ = domain_->current_.load(std::memory_order_seq_cst);
                lease_->slot_->value.store(view_, std::memory_order_seq_cst);
            } while (domain_->current_.load(std::memory_order_seq_cst) != view_);
            if (previous && previous != view_) domain_->ReclaimReleased();
        }
        void Reset() {
            if (!lease_) return;
            lease_->slot_->value.store(nullptr, std::memory_order_seq_cst);
            lease_->active_ = false; lease_ = nullptr;
            const bool retired = domain_->current_.load(std::memory_order_seq_cst) != view_;
            view_ = nullptr;
            if (retired) domain_->ReclaimReleased();
        }
    private:
        const HazardSnapshot* domain_;
        Lease* lease_ = nullptr;
        std::unique_ptr<Lease> nested_;
        const T* view_ = nullptr;
    };

    using Retired = std::vector<std::unique_ptr<const T>>;

    // External writer serialization spans preparation through Commit. Reserve
    // every publication allocation before the caller changes ownership. Do not
    // retain the retirement mutex across that caller's preparation: old readers
    // must remain able to finish and release their retired owners meanwhile.
    class PreparedPublication {
    public:
        PreparedPublication(PreparedPublication&&) = default;
        PreparedPublication(const PreparedPublication&) = delete;
        PreparedPublication& operator=(const PreparedPublication&) = delete;
        Retired Commit() noexcept {
            assert(domain_ && next_);
            std::lock_guard<std::mutex> lock(domain_->retirement_mutex_);
            assert(domain_->owner_.get() == expected_);
            // Readers can only reduce retired_.size() during preparation;
            // another publisher would violate external writer serialization.
            assert(domain_->retired_.capacity() >= domain_->retired_.size() + 1);
            assert(garbage_.capacity() >= domain_->retired_.size() + 1);
            return domain_->PublishLocked(std::move(next_), std::move(garbage_));
        }
    private:
        friend class HazardSnapshot;
        PreparedPublication(HazardSnapshot& domain, std::unique_ptr<const T> next)
            : domain_(&domain), next_(std::move(next)) {
            if (!next_) throw std::invalid_argument("null immutable publication");
            std::lock_guard<std::mutex> lock(domain.retirement_mutex_);
            domain.retired_.reserve(domain.retired_.size() + 1);
            garbage_.reserve(domain.retired_.size() + 1);
            expected_ = domain.owner_.get();
        }
        HazardSnapshot* domain_;
        std::unique_ptr<const T> next_;
        Retired garbage_;
        const T* expected_ = nullptr;
    };

    HazardSnapshot() : state_(std::make_shared<State>()) {}
    HazardSnapshot(const HazardSnapshot&) = delete;
    HazardSnapshot& operator=(const HazardSnapshot&) = delete;

    // Call with the writer's serialization held. Destroy the returned objects
    // after releasing it: metadata destruction can release file/cache owners.
    // After each collection, retired views are bounded by the pinned slots,
    // not by publication count or a stalled reader's wall-clock duration.
    Retired Publish(std::unique_ptr<const T> next) {
        if (!next) throw std::invalid_argument("null immutable publication");
        std::lock_guard<std::mutex> lock(retirement_mutex_);
        retired_.reserve(retired_.size() + 1);
        Retired garbage; garbage.reserve(retired_.size() + 1);
        return PublishLocked(std::move(next), std::move(garbage));
    }
    PreparedPublication PreparePublication(std::unique_ptr<const T> next) {
        return PreparedPublication(*this, std::move(next));
    }
    // Only the externally serialized publisher may use this borrowed pointer.
    // Reader reclamation never removes owner_; the next publication does.
    const T* PublishedForWriter() const noexcept {
        return current_.load(std::memory_order_relaxed);
    }
    // Terminal owner teardown only: all publishers and active readers have
    // joined, and no new reader can enter. Cached inactive Leases may retain
    // State for later destruction. Unlike publication, this needs no scratch
    // allocation and can release ownership during a failed constructor.
    // Never use for a healthy Close with surviving readers/iterators.
    void ClearAfterReadersJoined() noexcept {
        current_.store(nullptr, std::memory_order_seq_cst);
        owner_.reset();
        retired_.clear();
    }
    Retired Collect() const {
        std::lock_guard<std::mutex> lock(retirement_mutex_);
        return CollectLocked();
    }
    size_t RetiredCount() const {
        std::lock_guard<std::mutex> lock(retirement_mutex_);
        return retired_.size();
    }

private:
    Retired PublishLocked(std::unique_ptr<const T> next, Retired garbage) noexcept {
        current_.store(next.get(), std::memory_order_seq_cst);
        if (owner_) retired_.push_back(std::move(owner_));
        owner_ = std::move(next);
        CollectIntoLocked(garbage);
        return garbage;
    }
    // Guard destruction cannot allocate. Reclaim one unpinned owner at a time,
    // destroying it outside both mutexes. A validated holder either remains in
    // its slot for this scan or has already finished using the object.
    void ReclaimReleased() const {
        size_t remaining;
        { std::lock_guard<std::mutex> lock(retirement_mutex_); remaining = retired_.size(); }
        while (remaining--) {
            std::unique_ptr<const T> garbage;
            {
                std::lock_guard<std::mutex> retirement(retirement_mutex_);
                std::lock_guard<std::mutex> registry(state_->mutex);
                for (auto at = retired_.begin(); at != retired_.end(); ++at) {
                    bool pinned = false;
                    for (const auto& slot : state_->slots)
                        if (slot->value.load(std::memory_order_seq_cst) == at->get()) { pinned = true; break; }
                    if (!pinned) {
                        garbage = std::move(*at); retired_.erase(at); break;
                    }
                }
            }
            if (!garbage) break;
        }
    }
    Retired CollectLocked() const {
        Retired garbage; garbage.reserve(retired_.size());
        CollectIntoLocked(garbage);
        return garbage;
    }
    void CollectIntoLocked(Retired& garbage) const noexcept {
        // Registration can grow after preparation. Scan its live slots under
        // the registry lock rather than allocating a second pinned-pointer
        // vector after publishing the new owner.
        std::lock_guard<std::mutex> registry(state_->mutex);
        auto keep = retired_.begin();
        for (auto at = retired_.begin(); at != retired_.end(); ++at) {
            bool pinned = false;
            for (const auto& slot : state_->slots)
                if (slot->value.load(std::memory_order_seq_cst) == at->get()) { pinned = true; break; }
            if (pinned) {
                if (keep != at) *keep = std::move(*at);
                ++keep;
            } else garbage.push_back(std::move(*at));
        }
        retired_.erase(keep, retired_.end());
    }
    std::shared_ptr<State> state_;
    std::atomic<const T*> current_{nullptr};
    std::unique_ptr<const T> owner_;
    mutable std::mutex retirement_mutex_;
    mutable Retired retired_;
};
} // namespace axiom
#endif
