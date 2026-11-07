#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace axiom::detail {

class RouteExtentReadInvariant : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

struct RouteExtentReadPlan {
    size_t lanes = 1;
    uint64_t extra_bytes = 0;
};

// The serial reader already owns one block. Additional blocks and executor
// controls must fit unused space below the transfer's EXISTING peak charge.
// No new worker, resource setting, or larger route-memory allowance is needed.
inline RouteExtentReadPlan PlanRouteExtentRead(
    size_t blocks, size_t block_bytes, size_t workers, uint64_t spare_bytes) {
    constexpr uint64_t control_page = 4096;
    RouteExtentReadPlan plan;
    if (blocks < 2 || workers < 2 || block_bytes == 0 ||
        block_bytes > UINT64_MAX - control_page ||
        spare_bytes < 2 * control_page) return plan;
    const uint64_t extra_lane_bytes = block_bytes + control_page;
    const uint64_t funded = (spare_bytes - 2 * control_page) / extra_lane_bytes;
    const size_t additional = static_cast<size_t>(std::min<uint64_t>(
        std::min(blocks, workers) - 1, funded));
    if (additional == 0) return plan;
    plan.lanes = additional + 1;
    plan.extra_bytes = additional * extra_lane_bytes + 2 * control_page;
    return plan;
}

// Each claim assigns one immutable extent and an exclusive output interval.
// Only cursor assignment is locked; allocation, I/O, copying and callbacks run
// outside that lock. dispatch must join every accepted lane even on failure.
// The caller retains the chain, descriptor and output arrays through the join.
// It publishes the returned cursor only after the complete read succeeds.
template<class Extent, class ReadLane, class Dispatch>
uint32_t ReadRouteExtentChain(
    const Extent* extents, size_t capacity, uint32_t first, size_t records,
    size_t lanes, ReadLane&& read_lane, Dispatch&& dispatch) {
    if (extents == nullptr || records == 0 || lanes == 0 || first >= capacity)
        throw RouteExtentReadInvariant("invalid route extent read");
    struct Claim {
        Extent extent;
        size_t output;
    };
    std::mutex mutex;
    size_t claimed = 0;
    uint32_t next = first;
    auto claim = [&]() -> std::optional<Claim> {
        std::unique_lock<std::mutex> lock(mutex, std::defer_lock);
        if (lanes > 1) lock.lock();
        if (claimed == records) return std::nullopt;
        if (next >= capacity) throw RouteExtentReadInvariant("short route extent chain");
        const Extent extent = extents[next];
        if (extent.records == 0 || extent.records > records - claimed)
            throw RouteExtentReadInvariant("invalid route extent count");
        const size_t output = claimed;
        claimed += extent.records;
        next = extent.next;
        return Claim{extent, output};
    };
    auto lane = [&](size_t ordinal) { read_lane(ordinal, claim); };
    if (lanes == 1) lane(0);
    else dispatch(lanes, lane);
    if (claimed != records) throw RouteExtentReadInvariant("route read omitted records");
    return next;
}

}  // namespace axiom::detail
