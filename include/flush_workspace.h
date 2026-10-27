#pragma once

#include "bucket_metadata.h"
#include "record_page.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace axiom {

// The parallel path already replaces this much serial hash staging. Extra
// allowance is NOT free memory: it must be carved out of a live set's grant.
inline constexpr size_t kLegacyFlushWorkspaceBytes = 512 * 1024;

// Reserve 1/1024 of each actual generation grant (rounded DOWN to a page),
// before giving the rest to its shards. This is <0.1% of the unchanged shared
// pipeline cap, not a second pool or a flush-time acquisition. Actual key /
// chunk geometry is still checked against the granted allowance below.
inline size_t AdditionalFlushWorkspaceBytes(size_t generation_bytes) {
    return (generation_bytes / 1024 / 4096) * 4096;
}

struct FlushWorkspaceEstimate {
    uint64_t extra_lane_bytes = 0;
    uint64_t assembly_bytes = 0;
    uint64_t required_bytes = 0;
    uint64_t id_block = 0;
};

// Same conservative live-allocation bounds as the original parallel flush.
// Kept independent of the allowance so a large batch is not mistaken for an
// invalid batch. Wide arithmetic replaces the old fixed-size overflow guard.
inline std::optional<FlushWorkspaceEstimate> EstimateFlushWorkspace(
    size_t shards, size_t max_key_length, size_t pages_before_flush,
    size_t chunk_num_pages, uint64_t input_bytes, bool aligned, size_t lanes) {
    if (shards == 0 || shards > 4096 || max_key_length > 65536 ||
        chunk_num_pages == 0 || chunk_num_pages > 65536 ||
        pages_before_flush == 0 || pages_before_flush > 16384 ||
        (lanes != 2 && lanes != 4)) return std::nullopt;
    uint64_t leaves = 1;
    while (leaves < shards) leaves *= 2;
    using Wide = __uint128_t;
    const Wide c = chunk_num_pages - 1, l = max_key_length;
    const Wide restarts = (c + 31) / 32;
    const Wide stream = c * (l + 5), payload = c * (l + 11);
    const Wide encoded = 20 + 4 * restarts + payload;
    const Wide fence_peak = std::max({3 * stream,
        2 * stream + 8 * c + 4 * restarts + 3 * payload,
        2 * stream + 8 * c + 4 * restarts + 2 * payload + encoded,
        2 * stream + 2 * encoded + 24});
    const Wide extra = (lanes - 1) * (fence_peak + 65536 +
        96 * shards + 32 * leaves + pages_before_flush + 2048 + l);
    const Wide max_pages = (Wide{input_bytes} * (aligned ? 2 : 1) +
        kChecksummedPagePayload - 1) / kChecksummedPagePayload + lanes;
    const Wide id_block = max_pages / 16384 + 2;
    const Wide chunks = max_pages / chunk_num_pages + lanes;
    const Wide assembly = 65536 +
        3 * chunks * (sizeof(ChunkEntry) + sizeof(BucketMetadataBytes) + l) +
        3 * ((max_pages + 7) / 8 + lanes * 2048) +
        3 * lanes * id_block * sizeof(uint64_t);
    const Wide required = std::max(extra, assembly);
    if (required > std::numeric_limits<uint64_t>::max() ||
        id_block > std::numeric_limits<uint64_t>::max() / lanes)
        return std::nullopt;
    return FlushWorkspaceEstimate{static_cast<uint64_t>(extra),
        static_cast<uint64_t>(assembly), static_cast<uint64_t>(required),
        static_cast<uint64_t>(id_block)};
}

}  // namespace axiom
