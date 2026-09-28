#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace axiom {

// Advisory capacity policy, never write admission. Inputs are cumulative arena,
// record-block and flush-snapshot bytes allocated / removed by flush, plus cache
// requests. Hard reservations independently enforce correctness between ticks.
class PipelineCachePolicy {
public:
    static constexpr uint64_t kTickNs = 250000000;
    enum class IdleTailPolicy { kDrain, kRetainBounded };

    // This is independent of draining ALREADY sealed flush cohorts. Retention
    // keeps the existing write reservation, not just today's allocated bytes:
    // subsequent writes may use the granted growth without readmission. Leave
    // room for at least one viable successor; never pin the entire pipeline.
    // Empty/full tails and explicit flush/close boundaries are not retained.
    static bool RetainIdleTail(IdleTailPolicy policy, size_t pipeline_bytes,
                               size_t minimum_set_bytes, size_t tail_reservation,
                               bool has_records, bool write_full,
                               bool forced_boundary) {
        return policy == IdleTailPolicy::kRetainBounded && has_records &&
               !write_full && !forced_boundary && minimum_set_bytes != 0 &&
               tail_reservation != 0 && minimum_set_bytes < pipeline_bytes &&
               tail_reservation <= pipeline_bytes - minimum_set_bytes;
    }
    struct Sample {
        uint64_t now_ns = 0;
        uint64_t admitted_bytes = 0;
        uint64_t retired_bytes = 0;
        uint64_t read_requests = 0;
        uint64_t cache_misses = 0;
        uint64_t write_sequence = 0;
        size_t pipeline_bytes = 0;
        size_t reserved_bytes = 0;
        size_t minimum_set_bytes = 0;
        size_t cache_bytes = 0;
        size_t pending_memtables = 0;
    };
    struct Decision {
        size_t target_bytes = 0;
        size_t write_headroom_bytes = 0;
        uint64_t fill_bytes_per_sec = 0;
        uint64_t drain_bytes_per_sec = 0;
        bool idle_writes = false;
    };
    Decision Observe(const Sample& s) {
        Decision d;
        const size_t free = s.pipeline_bytes -
            std::min(s.reserved_bytes, s.pipeline_bytes);
        // Growth inside a live generation is ALREADY reserved. Forecasting it
        // again double-charges the write pipeline and evicts useful cache on
        // every lumpy flush interval. Only actual admission may reclaim loans.
        if (!previous_.now_ns || s.write_sequence != previous_.write_sequence ||
            s.admitted_bytes != previous_.admitted_bytes)
            last_write_ns_ = s.now_ns;
        d.idle_writes = s.now_ns >= last_write_ns_ &&
            s.now_ns - last_write_ns_ >= 16 * kTickNs;
        if (previous_.now_ns && s.now_ns > previous_.now_ns) {
            const auto dt = s.now_ns - previous_.now_ns;
            const auto fill = Delta(s.admitted_bytes, previous_.admitted_bytes);
            const auto drain = Delta(s.retired_bytes, previous_.retired_bytes);
            d.fill_bytes_per_sec = Rate(fill, dt);
            d.drain_bytes_per_sec = Rate(drain, dt);
            // Keep measured fill/drain as telemetry, not a second reservation.
            if (s.read_requests != previous_.read_requests) {
                // Hits alone need no extra capacity. A writer reclaim also
                // resets growth confirmation so the
                // next quiet tick does not immediately refill evicted slabs.
                if (s.cache_misses > previous_.cache_misses &&
                    s.cache_bytes >= previous_.cache_bytes && !s.pending_memtables)
                    growth_ticks_ = std::min(4u, growth_ticks_ + 1);
                else growth_ticks_ = 0;
            } else {
                growth_ticks_ = 0;
            }
        }
        d.target_bytes = free;
        // Pending writers block growth; their exact grants reclaim only the
        // bytes they need. Inactivity alone is not memory pressure either.
        if (s.pending_memtables) d.target_bytes = std::min(free, s.cache_bytes);
        if (d.target_bytes < s.cache_bytes || d.target_bytes == 0)
            growth_ticks_ = 0;
        if (d.target_bytes > s.cache_bytes) {
            // One second of demand before growth. Grow by at most 1/32 of
            // the pipeline per tick; shrink immediately. The hot path has no
            // allocation, controller lock, clock read, or per-Put counter.
            if (growth_ticks_ < 4) d.target_bytes = s.cache_bytes;
            else d.target_bytes = s.cache_bytes + std::min(
                d.target_bytes - s.cache_bytes,
                std::max<size_t>(2u << 20, s.pipeline_bytes / 32));
        }
        previous_ = s;
        return d;
    }
private:
    static uint64_t Delta(uint64_t a, uint64_t b) { return a >= b ? a - b : 0; }
    static uint64_t Rate(uint64_t bytes, uint64_t dt) {
        return static_cast<uint64_t>(std::min(
            static_cast<unsigned __int128>(bytes) * 1000000000 / dt,
            static_cast<unsigned __int128>(UINT64_MAX)));
    }
    Sample previous_;
    unsigned growth_ticks_ = 0;
    uint64_t last_write_ns_ = 0;
};

}  // namespace axiom
