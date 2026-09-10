#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <sys/mman.h>

namespace axiom::detail {

inline constexpr size_t kStreamingRouteReadBlockBytes = 64u << 10;
inline constexpr size_t kStreamingRouteReadControlBytes = 4096;
inline constexpr size_t kStreamingRouteMaxReadLanes = 8;

struct StreamingRouteBatchReadPlan {
    size_t lanes = 1;
    uint64_t scratch_bytes = 0;
};

// Lane zero borrows the journal's existing read block. The other buffers and
// cooperative task controls must fit the ALREADY ADMITTED mutation scratch,
// excluding the live SoA, replacement-map overlap and destination duplicate
// debt. Read buffers are destroyed before mutation allocates its workspace:
// the reservation covers max(read phase, mutation phase), never their sum.
inline StreamingRouteBatchReadPlan PlanStreamingRouteBatchRead(
    size_t block_count, uint64_t admitted_mutation_scratch_bytes,
    bool parallel_enabled) {
    StreamingRouteBatchReadPlan result;
    if (!parallel_enabled) return result;
    // Read lanes divide physical blocks, not hash-prefix bits. They need not
    // be powers of two: the existing eight-lane mutation reservation funds
    // seven read lanes but falls just short of eight. Use only its already
    // admitted scratch, without shrinking batches or borrowing another credit.
    for (size_t lanes = 2; lanes <= kStreamingRouteMaxReadLanes; ++lanes) {
        const uint64_t bytes = (lanes - 1u) * kStreamingRouteReadBlockBytes +
            (lanes + 1u) * kStreamingRouteReadControlBytes;
        if (lanes > block_count || bytes > admitted_mutation_scratch_bytes)
            break;
        result = {lanes, bytes};
    }
    return result;
}

// A validated immutable journal block. records remains valid until the next
// read on the same lane; it may refer to scratch or the journal's RAM tail.
struct StreamingRouteBatchBlock {
    const uint8_t* records = nullptr;
    size_t count = 0;
    bool ahead_of_global_minimum = false;
    uint64_t physical_read_bytes = 0;
};

struct StreamingRouteBatchReadStats {
    uint64_t blocks = 0;
    uint64_t records = 0;
    uint64_t early_blocks = 0;
    uint64_t early_records = 0;
    uint64_t physical_read_bytes = 0;
    // load_elapsed_ns is whole-stage wall time. The other durations SUM child
    // elapsed intervals (read includes validation); neither is a CPU measure.
    uint64_t load_elapsed_ns = 0;
    uint64_t read_elapsed_ns = 0;
    uint64_t transpose_elapsed_ns = 0;
    size_t lanes = 1;
    uint64_t scratch_bytes = 0;
};

namespace streaming_route_batch_reader_internal {

class ReadBuffer {
public:
    explicit ReadBuffer(uint8_t* borrowed) : data_(borrowed), owned_(borrowed == nullptr) {
        if (owned_) {
            void* memory = ::mmap(nullptr, kStreamingRouteReadBlockBytes,
                                  PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) throw std::bad_alloc();
            data_ = static_cast<uint8_t*>(memory);
        }
    }
    ~ReadBuffer() {
        if (owned_) ::munmap(data_, kStreamingRouteReadBlockBytes);
    }
    ReadBuffer(const ReadBuffer&) = delete;
    ReadBuffer& operator=(const ReadBuffer&) = delete;
    uint8_t* data() const { return data_; }
private:
    uint8_t* data_;
    bool owned_;
};

template <size_t FixedMaskBytes>
inline void Transpose(const uint8_t* records, size_t count, size_t mask_bytes,
                      uint64_t* hashes, uint8_t* masks) {
    const size_t width = FixedMaskBytes == 0 ? mask_bytes : FixedMaskBytes;
    for (size_t i = 0; i < count; ++i) {
        std::memcpy(hashes + i, records + i * (8u + width), 8);
        std::memcpy(masks + i * width, records + i * (8u + width) + 8, width);
    }
}

using Clock = std::chrono::steady_clock;
inline uint64_t Elapsed(Clock::time_point begin, Clock::time_point end) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
}

}  // namespace streaming_route_batch_reader_internal

// Exclusive-consumer protocol:
//  1. The caller freezes an entire already-published physical block extent.
//  2. read_block(ordinal, aligned_buffer) validates that extent's immutable
//     header, ordinal, exact count, and every producer frontier; it never
//     modifies the journal cursor/cache. Different ordinals may run together.
//  3. dispatch(lanes, callback) MUST join every submitted child before returning
//     OR throwing, as CompactionRoutePipeline::RunCooperatively does. This is
//     the existing fill-before-mutation dependency, not a producer barrier.
//  4. Only after this function succeeds does the caller commit the whole cursor
//     extent once, then enter mutation. On failure the cursor is unchanged;
//     partial destination writes are scratch, never published routes.
// No record-sized intermediate allocation: each lane transposes directly into
// its disjoint final SoA span. The caller owns those arrays throughout dispatch.
template <class ReadBlock, class Dispatch>
StreamingRouteBatchReadStats ReadStreamingRouteBatch(
    size_t records, size_t block_records, size_t mask_bytes,
    uint64_t admitted_mutation_scratch_bytes, bool parallel_enabled,
    uint8_t* journal_read_buffer, uint64_t* hashes, uint8_t* masks,
    ReadBlock&& read_block, Dispatch&& dispatch, bool measure_elapsed = false) {
    if (records == 0 || block_records == 0 || mask_bytes == 0 ||
        mask_bytes > kStreamingRouteReadBlockBytes - 8u ||
        block_records > kStreamingRouteReadBlockBytes / (8u + mask_bytes) ||
        records > SIZE_MAX / sizeof(uint64_t) || records > SIZE_MAX / mask_bytes ||
        journal_read_buffer == nullptr || hashes == nullptr || masks == nullptr ||
        reinterpret_cast<uintptr_t>(journal_read_buffer) % 4096u != 0)
        throw std::invalid_argument("invalid streaming route batch read");
    const size_t block_count = 1u + (records - 1u) / block_records;
    const auto plan = PlanStreamingRouteBatchRead(
        block_count, admitted_mutation_scratch_bytes, parallel_enabled);
    struct alignas(64) LaneStats {
        StreamingRouteBatchReadStats value;
    };
    std::array<LaneStats, kStreamingRouteMaxReadLanes> local{};
    static_assert(sizeof(local) < kStreamingRouteReadControlBytes,
                  "fixed read reduction must fit existing parent control page");
    using namespace streaming_route_batch_reader_internal;
    const auto begin = measure_elapsed ? Clock::now() : Clock::time_point{};
    const auto read_lane = [&](size_t lane) {
        if (lane >= plan.lanes)
            throw std::logic_error("invalid streaming route read lane");
        ReadBuffer buffer(lane == 0 ? journal_read_buffer : nullptr);
        auto& stats = local[lane].value;
        const size_t quotient = block_count / plan.lanes;
        const size_t remainder = block_count % plan.lanes;
        const size_t first = lane * quotient + std::min(lane, remainder);
        const size_t end = first + quotient + (lane < remainder);
        for (size_t block = first; block < end; ++block) {
            const size_t output = block * block_records;
            const size_t expected = std::min(block_records, records - output);
            const auto read_begin = measure_elapsed ? Clock::now() : Clock::time_point{};
            const StreamingRouteBatchBlock input = read_block(block, buffer.data());
            const auto copy_begin = measure_elapsed ? Clock::now() : Clock::time_point{};
            if (input.records == nullptr || input.count != expected ||
                input.physical_read_bytes > kStreamingRouteReadBlockBytes)
                throw std::logic_error("invalid streaming route batch block");
            if (mask_bytes == 1)
                Transpose<1>(input.records, expected, mask_bytes,
                             hashes + output, masks + output);
            else if (mask_bytes == 2)
                Transpose<2>(input.records, expected, mask_bytes,
                             hashes + output, masks + output * 2u);
            else
                Transpose<0>(input.records, expected, mask_bytes,
                             hashes + output, masks + output * mask_bytes);
            if (measure_elapsed) {
                stats.read_elapsed_ns += Elapsed(read_begin, copy_begin);
                stats.transpose_elapsed_ns += Elapsed(copy_begin, Clock::now());
            }
            ++stats.blocks;
            stats.records += expected;
            stats.physical_read_bytes += input.physical_read_bytes;
            if (input.ahead_of_global_minimum) {
                ++stats.early_blocks;
                stats.early_records += expected;
            }
        }
    };
    if (plan.lanes == 1) read_lane(0);
    else dispatch(plan.lanes, read_lane);
    StreamingRouteBatchReadStats result;
    result.lanes = plan.lanes;
    result.scratch_bytes = plan.scratch_bytes;
    for (size_t lane = 0; lane < plan.lanes; ++lane) {
        const auto& stats = local[lane].value;
        result.blocks += stats.blocks;
        result.records += stats.records;
        result.early_blocks += stats.early_blocks;
        result.early_records += stats.early_records;
        result.physical_read_bytes += stats.physical_read_bytes;
        result.read_elapsed_ns += stats.read_elapsed_ns;
        result.transpose_elapsed_ns += stats.transpose_elapsed_ns;
    }
    if (result.records != records || result.blocks != block_count)
        throw std::logic_error("streaming route read dispatch omitted work");
    if (measure_elapsed) result.load_elapsed_ns = Elapsed(begin, Clock::now());
    return result;
}

}  // namespace axiom::detail
