#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>

namespace axiom::detail {

// Up to four native flush producers borrow disjoint ranges of their caller's single
// hash array. Only Run's caller persists witnesses, so parallel page production
// never creates a second accumulated/compressed SST witness. A slot owns only
// its segment name and a span, not a hash copy or a growing descriptor queue.
//
// One producer owns each lane and calls ProducerFinished exactly once, also on
// failure. Run has one caller and runs once. The coordinator outlives all calls;
// SubmitAndWait borrows hashes until it returns. SubmitFinal instead borrows
// caller-owned hashes until Run returns/throws: the producer may finish while
// persistence is pending, but the outer flush still owns the span. Neither
// acceptance nor ProducerFinished means durable success; only Run does.
class FlushWitnessCoordinator {
public:
    using Persist = std::function<bool(const std::string&, const uint64_t*, size_t)>;

    explicit FlushWitnessCoordinator(size_t lanes = 2) : lanes_(lanes) {
        if (lanes == 0 || lanes > slots_.size())
            throw std::invalid_argument("flush witness lane count must be between one and four");
    }

    bool SubmitAndWait(size_t lane, const std::string& segment_id,
                       const uint64_t* hashes, size_t count) {
        CheckLane(lane);
        if (segment_id.empty() || (count != 0 && hashes == nullptr))
            throw std::invalid_argument("invalid flush witness descriptor");
        std::unique_lock<std::mutex> lock(mutex_);
        Slot& slot = slots_[lane];
        if (slot.finished || slot.occupied || slot.final_submitted)
            throw std::logic_error("flush witness lane already finished or occupied");
        if (aborted_) return false;
        // Assign the potentially allocating name before publishing the slot.
        slot.segment_id = segment_id;
        slot.hashes = hashes;
        slot.count = count;
        slot.occupied = true;
        changed_.notify_all();
        changed_.wait(lock, [&] {
            return !slot.occupied || (aborted_ && !slot.processing);
        });
        const bool success = !aborted_;
        // On cancellation Run may never visit a queued slot. Its producer
        // reclaims it only after proving no callback can still hold its span.
        if (slot.occupied) ClearDescriptor(slot);
        changed_.notify_all();
        return success;
    }

    // The last SST has drained and fsynced. Its hashes belong to the outer
    // flush, not the worker, so retaining this one descriptor need not retain
    // an executor worker. The caller must still call ProducerFinished, even if
    // later cleanup fails, and must keep the span immutable until Run exits.
    bool SubmitFinal(size_t lane, const std::string& segment_id,
                     const uint64_t* hashes, size_t count) {
        CheckLane(lane);
        if (segment_id.empty() || (count != 0 && hashes == nullptr))
            throw std::invalid_argument("invalid final flush witness descriptor");
        std::lock_guard<std::mutex> lock(mutex_);
        Slot& slot = slots_[lane];
        if (slot.finished || slot.occupied || slot.final_submitted)
            throw std::logic_error("flush witness lane already finished or occupied");
        if (aborted_) return false;
        // A throwing name allocation must not publish a partial descriptor.
        slot.segment_id = segment_id;
        slot.hashes = hashes;
        slot.count = count;
        slot.final_submitted = true;
        slot.occupied = true;
        changed_.notify_all();
        return true;
    }

    void ProducerFinished(size_t lane) {
        CheckLane(lane);
        std::lock_guard<std::mutex> lock(mutex_);
        Slot& slot = slots_[lane];
        if (slot.finished || (slot.occupied && !slot.final_submitted))
            throw std::logic_error("flush witness producer finished twice or while submitting");
        slot.finished = true;
        changed_.notify_all();
    }

    void Abort() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        aborted_ = true;
        changed_.notify_all();
    }

    bool Run(const Persist& persist) {
        if (!persist) throw std::invalid_argument("missing flush witness callback");
        std::unique_lock<std::mutex> lock(mutex_);
        if (run_started_)
            throw std::logic_error("flush witness consumer started twice");
        run_started_ = true;
        for (;;) {
            changed_.wait(lock, [&] {
                return aborted_ || AllFinished() || ReadyLane() != lanes_;
            });
            if (aborted_) return false;
            const size_t lane = ReadyLane();
            // Finished producers can still have a final descriptor. Persist
            // every ready slot before declaring the whole flush durable.
            if (lane == lanes_) return true;
            Slot& slot = slots_[lane];
            slot.processing = true;
            next_lane_ = (lane + 1) % lanes_;
            changed_.notify_all();
            lock.unlock();
            bool success = false;
            try {
                success = persist(slot.segment_id, slot.hashes, slot.count);
            } catch (...) {
                lock.lock();
                aborted_ = true;
                ClearDescriptor(slot);
                changed_.notify_all();
                throw;
            }
            lock.lock();
            if (!success) aborted_ = true;
            ClearDescriptor(slot);
            changed_.notify_all();
            if (aborted_) return false;
        }
    }

private:
    friend struct FlushWitnessCoordinatorTestPeer;

    struct Slot {
        std::string segment_id;
        const uint64_t* hashes = nullptr;
        size_t count = 0;
        bool occupied = false;
        bool processing = false;
        bool finished = false;
        bool final_submitted = false;
    };

    void CheckLane(size_t lane) const {
        if (lane >= lanes_) throw std::out_of_range("invalid flush witness lane");
    }

    static void ClearDescriptor(Slot& slot) {
        slot.segment_id.clear();
        slot.hashes = nullptr;
        slot.count = 0;
        slot.processing = false;
        slot.occupied = false;
    }

    bool AllFinished() const {
        for (size_t lane = 0; lane < lanes_; ++lane)
            if (!slots_[lane].finished) return false;
        return true;
    }

    size_t ReadyLane() const {
        for (size_t offset = 0; offset < lanes_; ++offset) {
            const size_t lane = (next_lane_ + offset) % lanes_;
            if (slots_[lane].occupied && !slots_[lane].processing) return lane;
        }
        return lanes_;
    }

    const size_t lanes_;
    std::array<Slot, 4> slots_;
    std::mutex mutex_;
    std::condition_variable changed_;
    size_t next_lane_ = 0;
    bool aborted_ = false;
    bool run_started_ = false;
};

}  // namespace axiom::detail
