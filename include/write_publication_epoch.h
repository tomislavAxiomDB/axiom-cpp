#pragma once

#include <atomic>
#include <cstdint>

namespace axiom {

// A stable latest-read view across concurrent, independently owned images.
// Counters name publication events, not keys, writers, or reserved capacity.
class WritePublicationEpoch {
public:
    class Publication {
    public:
        Publication(const Publication&) = delete;
        Publication& operator=(const Publication&) = delete;
        ~Publication() { Complete(); }
        void Complete() noexcept {
            if (!epoch_) return;
            epoch_->completed_.fetch_add(1, std::memory_order_seq_cst);
            epoch_ = nullptr;
        }
    private:
        friend class WritePublicationEpoch;
        explicit Publication(WritePublicationEpoch& epoch) noexcept : epoch_(&epoch) {
            epoch_->started_.fetch_add(1, std::memory_order_seq_cst);
        }
        WritePublicationEpoch* epoch_;
    };

    Publication Begin() noexcept { return Publication(*this); }
    bool TryRead(uint64_t& stamp) const noexcept {
        stamp = started_.load(std::memory_order_seq_cst);
        return completed_.load(std::memory_order_seq_cst) == stamp;
    }
    bool Unchanged(uint64_t stamp) const noexcept {
        return started_.load(std::memory_order_seq_cst) == stamp &&
               completed_.load(std::memory_order_seq_cst) == stamp;
    }
private:
    std::atomic<uint64_t> started_{0};
    std::atomic<uint64_t> completed_{0};
};

} // namespace axiom
