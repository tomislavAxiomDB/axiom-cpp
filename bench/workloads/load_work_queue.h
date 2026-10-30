#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <stdexcept>

// Scheduling only: no row buffers, transaction boundary or memory allowance.
// Cap each range by the engine's existing byte/transaction budget; small
// datasets additionally retain at least callers^2 available ranges.
// Faster workers claim more chunks; the last worker owns at most one chunk.
class LoadWorkQueue {
public:
    LoadWorkQueue(uint64_t records, uint64_t callers, uint64_t maximum = UINT64_MAX) : records_(records) {
        if (!callers) throw std::invalid_argument("load requires callers");
        if (!maximum) throw std::invalid_argument("zero load chunk limit");
        const auto per_caller = records / callers + (records % callers != 0);
        chunk_ = std::max<uint64_t>(1, per_caller / callers + (per_caller % callers != 0));
        chunk_ = std::min(chunk_, maximum);
    }
    bool Claim(uint64_t& begin, uint64_t& end, uint64_t maximum = UINT64_MAX) {
        if (!maximum) throw std::invalid_argument("zero load claim limit");
        auto next = next_.load(std::memory_order_relaxed);
        while (next < records_) {
            const auto count = std::min({chunk_, maximum, records_ - next});
            if (next_.compare_exchange_weak(next, next + count, std::memory_order_relaxed)) {
                begin = next; end = next + count; return true;
            }
        }
        return false;
    }
    uint64_t chunk() const { return chunk_; }
private:
    const uint64_t records_;
    uint64_t chunk_;
    alignas(64) std::atomic<uint64_t> next_{0};
};
