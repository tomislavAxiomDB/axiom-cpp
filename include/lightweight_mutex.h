#ifndef LIGHTWEIGHT_MUTEX_H
#define LIGHTWEIGHT_MUTEX_H

#include <atomic>
#include <cstdint>
#include <thread>

namespace axiom {

// LightweightMutex is a small mutex implementation using pure spinlock
// Uses only 8 bytes (uint64_t) for state
// Optimized for extremely rare contention scenarios
class LightweightMutex {
public:
    LightweightMutex() : state_(0) {}
    
    // Non-copyable
    LightweightMutex(const LightweightMutex&) = delete;
    LightweightMutex& operator=(const LightweightMutex&) = delete;
    
    // Movable
    LightweightMutex(LightweightMutex&&) = default;
    LightweightMutex& operator=(LightweightMutex&&) = default;
    
    void Lock() {
        // Fast path: try to acquire lock with CAS
        uint64_t expected = 0;
        if (state_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
            return; // Lock acquired
        }
        
        // Slow path: lock is held, spin with exponential backoff
        int spinCount = 4;
        while (true) {
            // Spin loop
            for (int i = 0; i < spinCount; ++i) {
                if (state_.load(std::memory_order_relaxed) == 0) {
                    expected = 0;
                    if (state_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
                        return;
                    }
                }
            }
            
            // Yield to other threads
            std::this_thread::yield();
            
            // Try to acquire lock again
            expected = 0;
            if (state_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
                return;
            }
            
            // Exponential backoff: increase spin count (capped at reasonable limit)
            if (spinCount < 256) {
                spinCount *= 2;
            }
        }
    }
    
    void Unlock() {
        // Clear lock bit
        state_.fetch_and(~1, std::memory_order_release);
    }
    
    bool TryLock() {
        uint64_t expected = 0;
        return state_.compare_exchange_weak(expected, 1, std::memory_order_acquire);
    }
    
private:
    // State bits:
    // Bit 0: Lock held (1 = locked, 0 = unlocked)
    // Bits 1-63: Reserved for future use
    std::atomic<uint64_t> state_;
    
    static_assert(sizeof(std::atomic<uint64_t>) == 8, "LightweightMutex must be 8 bytes");
};

static_assert(sizeof(LightweightMutex) == 8, "LightweightMutex must be 8 bytes");

} // namespace axiom

#endif // LIGHTWEIGHT_MUTEX_H

