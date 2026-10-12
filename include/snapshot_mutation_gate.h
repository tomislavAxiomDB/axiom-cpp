#pragma once

#include <atomic>
#include <mutex>
#include <shared_mutex>

namespace axiom {
// Compaction filters change a value without assigning a new write sequence.
// New snapshots must therefore register either before those mutations start
// or after publication. Existing snapshots cause the caller to skip filtering.
// Filter jobs share the gate; a waiting snapshot prevents new filter jobs from
// extending the wait. Ordinary point reads/writes never enter this gate.
class SnapshotMutationGate {
public:
    std::unique_lock<std::shared_mutex> BeginSnapshot() {
        struct Waiting {
            std::atomic<size_t>& count;
            explicit Waiting(std::atomic<size_t>& n) : count(n) { count.fetch_add(1, std::memory_order_acq_rel); }
            ~Waiting() { count.fetch_sub(1, std::memory_order_release); }
        } waiting(waiters_);
        return std::unique_lock<std::shared_mutex>(mutex_);
    }
    std::shared_lock<std::shared_mutex> TryCompaction() {
        std::shared_lock<std::shared_mutex> result(mutex_, std::defer_lock);
        if (waiters_.load(std::memory_order_acquire) == 0) (void)result.try_lock();
        return result;
    }
    size_t WaitingSnapshots() const { return waiters_.load(std::memory_order_acquire); }
private:
    std::shared_mutex mutex_;
    std::atomic<size_t> waiters_{0};
};
} // namespace axiom
