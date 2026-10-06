#pragma once

// LOSSLESS, DIRECTLY SEARCHABLE INTRA-CHUNK FENCES.
//
// Legacy mode stores one zstd frame containing the varint-framed separator
// stream.  A lookup must inflate the complete frame and walk, on average, half
// of its separators.  Restart mode instead stores the directly searchable
// format below in the same length-delimited ChunkEntry::compressed_data field.
//
// Restart fences are the sole database format. Writers build only restart
// blobs and readers decode only restart blobs; legacy support remains below
// only so the format audit and unit tests can compare encoders in isolation.
// Construction failure fails the enclosing flush/compaction rather than
// silently changing formats. The bounded per-chunk construction workspace
// remains observable below.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

#include <zstd.h>

#include "sep_compress.h"
#include "varint.h"

namespace axiom {

constexpr std::array<uint8_t, 4> kRestartFenceMagic{{'A', 'X', 'F', 'R'}};
constexpr uint8_t kRestartFenceVersion = 1;
constexpr uint16_t kRestartFenceInterval = 32;

enum class RestartFenceMode : uint8_t {
    kFixed8Delta = 1,
    kFrontCoded = 2,
};

struct FenceFormatBuildCounters {
    std::atomic<uint64_t> chunks_considered{0};
    std::atomic<uint64_t> restart_selected{0};
    std::atomic<uint64_t> legacy_selected{0};
    std::atomic<uint64_t> legacy_bytes{0};
    std::atomic<uint64_t> restart_bytes{0};
    std::atomic<uint64_t> selected_bytes{0};
    std::atomic<uint64_t> restart_encode_failures{0};
    std::atomic<uint64_t> restart_oversize_aborts{0};
    std::atomic<uint64_t> build_workspace_current{0};
    std::atomic<uint64_t> build_workspace_peak{0};
};

inline FenceFormatBuildCounters& FenceFormatBuildStats() {
    static FenceFormatBuildCounters stats;
    return stats;
}

inline constexpr bool RestartFenceEnabled() noexcept {
    return true;
}

template <typename ByteContainer>
inline bool IsRestartFenceBlob(const ByteContainer& blob) {
    return blob.size() >= kRestartFenceMagic.size() &&
           std::memcmp(blob.data(), kRestartFenceMagic.data(),
                       kRestartFenceMagic.size()) == 0;
}

namespace fence_restart_detail {

constexpr size_t kHeaderBytes = 20;

inline void AppendU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

inline void AppendU32(std::vector<uint8_t>& out, uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8)
        out.push_back(static_cast<uint8_t>(value >> shift));
}

inline bool ReadU16(const uint8_t* data, size_t size, size_t off,
                    uint16_t* value) {
    if (off > size || size - off < 2) return false;
    *value = static_cast<uint16_t>(data[off]) |
             static_cast<uint16_t>(data[off + 1]) << 8;
    return true;
}

inline bool ReadU32(const uint8_t* data, size_t size, size_t off,
                    uint32_t* value) {
    if (off > size || size - off < 4) return false;
    *value = static_cast<uint32_t>(data[off]) |
             static_cast<uint32_t>(data[off + 1]) << 8 |
             static_cast<uint32_t>(data[off + 2]) << 16 |
             static_cast<uint32_t>(data[off + 3]) << 24;
    return true;
}

inline void AppendVarint64(std::vector<uint8_t>& out, uint64_t value) {
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7f);
        value >>= 7;
        if (value != 0) byte |= 0x80;
        out.push_back(byte);
    } while (value != 0);
}

inline size_t Varint64Size(uint64_t value) {
    size_t bytes = 1;
    while (value >= 0x80) {
        value >>= 7;
        ++bytes;
    }
    return bytes;
}

// The stored fences are usually minimal distinguishing prefixes (commonly
// 3--4 bytes for the 8-byte TurtleKV keys), not complete user keys.  Prefix
// and suffix lengths therefore fit in one byte almost always.  A high nibble
// of 0xf is the escape for arbitrary-length keys.
inline size_t FrontTagSize(size_t prefix, size_t suffix) {
    return prefix <= 14 && suffix <= 15
        ? 1
        : 1 + Varint64Size(prefix) + Varint64Size(suffix);
}

inline void AppendFrontTag(std::vector<uint8_t>& out, size_t prefix,
                           size_t suffix) {
    if (prefix <= 14 && suffix <= 15) {
        out.push_back(static_cast<uint8_t>((prefix << 4) | suffix));
        return;
    }
    out.push_back(0xf0);
    AppendVarint64(out, prefix);
    AppendVarint64(out, suffix);
}

inline bool ReadVarint64(const uint8_t* data, size_t size, size_t* off,
                         uint64_t* value) {
    uint64_t result = 0;
    unsigned shift = 0;
    for (unsigned i = 0; i < 10; ++i) {
        if (*off >= size) return false;
        const uint8_t byte = data[(*off)++];
        if (shift == 63 && (byte & 0x7e) != 0) return false;
        result |= static_cast<uint64_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            *value = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

inline bool ReadFrontTag(const uint8_t* data, size_t size, size_t* off,
                         uint64_t* prefix, uint64_t* suffix) {
    if (*off >= size) return false;
    const uint8_t tag = data[(*off)++];
    if ((tag >> 4) != 0xf) {
        *prefix = tag >> 4;
        *suffix = tag & 0x0f;
        return true;
    }
    if (tag != 0xf0) return false;
    return ReadVarint64(data, size, off, prefix) &&
           ReadVarint64(data, size, off, suffix);
}

inline uint64_t LoadBigEndian64(const uint8_t* data) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value = (value << 8) | data[i];
    return value;
}

inline void StoreBigEndian64(uint64_t value, uint8_t* data) {
    for (int i = 7; i >= 0; --i) {
        data[i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
}

inline int Compare(const std::vector<uint8_t>& key,
                   const uint8_t* separator, size_t separator_size) {
    const size_t common = std::min(key.size(), separator_size);
    const int cmp = common == 0 ? 0 : std::memcmp(key.data(), separator, common);
    if (cmp != 0) return cmp;
    if (key.size() < separator_size) return -1;
    if (key.size() > separator_size) return 1;
    return 0;
}

struct SeparatorSlice {
    uint32_t off = 0;
    uint32_t len = 0;
};

struct Header {
    RestartFenceMode mode = RestartFenceMode::kFrontCoded;
    uint16_t interval = 0;
    uint32_t separators = 0;
    uint32_t restarts = 0;
    uint8_t offset_width = 0;
    size_t directory_off = kHeaderBytes;
    size_t payload_off = 0;
};

template <typename ByteContainer>
inline bool ParseHeader(const ByteContainer& blob, Header* header) {
    if (!IsRestartFenceBlob(blob) || blob.size() < kHeaderBytes ||
        blob[4] != kRestartFenceVersion)
        return false;
    const uint8_t mode = blob[5];
    if (mode != static_cast<uint8_t>(RestartFenceMode::kFixed8Delta) &&
        mode != static_cast<uint8_t>(RestartFenceMode::kFrontCoded))
        return false;
    header->mode = static_cast<RestartFenceMode>(mode);
    if (!ReadU16(blob.data(), blob.size(), 6, &header->interval) ||
        !ReadU32(blob.data(), blob.size(), 8, &header->separators) ||
        !ReadU32(blob.data(), blob.size(), 12, &header->restarts))
        return false;
    header->offset_width = blob[16];
    if (header->interval == 0 ||
        (header->offset_width != 2 && header->offset_width != 4) ||
        header->restarts !=
            (header->separators + header->interval - 1) / header->interval)
        return false;
    const uint64_t directory_bytes =
        static_cast<uint64_t>(header->restarts) * header->offset_width;
    if (directory_bytes > blob.size() - kHeaderBytes) return false;
    header->payload_off = kHeaderBytes + static_cast<size_t>(directory_bytes);
    return header->payload_off <= blob.size();
}

template <typename ByteContainer>
inline bool RestartOffset(const ByteContainer& blob,
                          const Header& header, uint32_t restart,
                          size_t* absolute_off) {
    if (restart >= header.restarts) return false;
    const size_t off = header.directory_off +
                       static_cast<size_t>(restart) * header.offset_width;
    uint32_t relative = 0;
    if (header.offset_width == 2) {
        uint16_t small = 0;
        if (!ReadU16(blob.data(), blob.size(), off, &small)) return false;
        relative = small;
    } else if (!ReadU32(blob.data(), blob.size(), off, &relative)) {
        return false;
    }
    if (relative > blob.size() - header.payload_off) return false;
    *absolute_off = header.payload_off + relative;
    return *absolute_off <= blob.size();
}

template <typename ByteContainer>
inline bool FirstKey(const ByteContainer& blob, const Header& header,
                     uint32_t restart, const uint8_t** key, size_t* key_size) {
    size_t off = 0;
    if (!RestartOffset(blob, header, restart, &off)) return false;
    if (header.mode == RestartFenceMode::kFixed8Delta) {
        if (off > blob.size() || blob.size() - off < 8) return false;
        *key = blob.data() + off;
        *key_size = 8;
        return true;
    }
    uint64_t length = 0;
    if (!ReadVarint64(blob.data(), blob.size(), &off, &length) ||
        length > blob.size() - off)
        return false;
    *key = blob.data() + off;
    *key_size = static_cast<size_t>(length);
    return true;
}

}  // namespace fence_restart_detail

inline bool EncodeRestartFence(const uint8_t* stream, size_t stream_size,
                               uint32_t expected_separators,
                               std::vector<uint8_t>* encoded,
                               size_t encoded_size_limit =
                                   std::numeric_limits<size_t>::max(),
                               bool* hit_size_limit = nullptr) {
    using namespace fence_restart_detail;
    if (hit_size_limit != nullptr) *hit_size_limit = false;
    if (encoded == nullptr || (stream == nullptr && stream_size != 0))
        return false;

    const size_t restart_count =
        (static_cast<size_t>(expected_separators) +
         kRestartFenceInterval - 1) /
        kRestartFenceInterval;
    size_t payload_limit = std::numeric_limits<size_t>::max();
    if (encoded_size_limit != std::numeric_limits<size_t>::max()) {
        const size_t dir2 = restart_count * 2;
        const size_t dir4 = restart_count * 4;
        size_t small_limit = 0;
        if (encoded_size_limit >= kHeaderBytes + dir2) {
            small_limit = std::min<size_t>(
                UINT16_MAX, encoded_size_limit - kHeaderBytes - dir2);
        }
        size_t large_limit = 0;
        if (encoded_size_limit >= kHeaderBytes + dir4) {
            const size_t candidate =
                encoded_size_limit - kHeaderBytes - dir4;
            if (candidate > UINT16_MAX) large_limit = candidate;
        }
        payload_limit = std::max(small_limit, large_limit);
        if (payload_limit == 0 && expected_separators != 0) {
            if (hit_size_limit != nullptr) *hit_size_limit = true;
            return false;
        }
    }
    const auto can_append = [payload_limit](size_t have, size_t add) {
        return have <= payload_limit && add <= payload_limit - have;
    };

    std::vector<SeparatorSlice> separators;
    separators.reserve(expected_separators);
    size_t stream_off = 0;
    while (stream_off < stream_size) {
        const auto decoded = DecodeVarint(stream + stream_off,
                                          stream_size - stream_off);
        if (decoded.second == 0) return false;
        stream_off += decoded.second;
        if (decoded.first > stream_size - stream_off ||
            stream_off > std::numeric_limits<uint32_t>::max() ||
            decoded.first > std::numeric_limits<uint32_t>::max())
            return false;
        separators.push_back({static_cast<uint32_t>(stream_off), decoded.first});
        stream_off += decoded.first;
    }
    if (stream_off != stream_size || separators.size() != expected_separators)
        return false;

    const bool fixed8 = !separators.empty() && std::all_of(
        separators.begin(), separators.end(),
        [](const SeparatorSlice& separator) { return separator.len == 8; });
    const RestartFenceMode mode = fixed8 ? RestartFenceMode::kFixed8Delta
                                         : RestartFenceMode::kFrontCoded;
    std::vector<uint8_t> payload;
    payload.reserve(std::min(stream_size, payload_limit));
    std::vector<uint32_t> offsets;
    offsets.reserve((separators.size() + kRestartFenceInterval - 1) /
                    kRestartFenceInterval);

    for (size_t base = 0; base < separators.size();
         base += kRestartFenceInterval) {
        if (payload.size() > std::numeric_limits<uint32_t>::max()) return false;
        offsets.push_back(static_cast<uint32_t>(payload.size()));
        const size_t end = std::min(separators.size(),
                                    base + kRestartFenceInterval);
        const SeparatorSlice first = separators[base];
        const uint8_t* first_key = stream + first.off;
        if (mode == RestartFenceMode::kFixed8Delta) {
            if (!can_append(payload.size(), 8)) {
                if (hit_size_limit != nullptr) *hit_size_limit = true;
                return false;
            }
            payload.insert(payload.end(), first_key, first_key + 8);
            uint64_t previous = LoadBigEndian64(first_key);
            for (size_t i = base + 1; i < end; ++i) {
                const uint64_t current = LoadBigEndian64(stream + separators[i].off);
                if (current < previous) return false;
                if (!can_append(payload.size(), Varint64Size(current - previous))) {
                    if (hit_size_limit != nullptr) *hit_size_limit = true;
                    return false;
                }
                AppendVarint64(payload, current - previous);
                previous = current;
            }
        } else {
            const size_t first_prefix = Varint64Size(first.len);
            if (!can_append(payload.size(), first_prefix) ||
                !can_append(payload.size() + first_prefix, first.len)) {
                if (hit_size_limit != nullptr) *hit_size_limit = true;
                return false;
            }
            AppendVarint64(payload, first.len);
            payload.insert(payload.end(), first_key, first_key + first.len);
            SeparatorSlice previous = first;
            for (size_t i = base + 1; i < end; ++i) {
                const SeparatorSlice current = separators[i];
                const size_t max_prefix = std::min<size_t>(previous.len, current.len);
                size_t prefix = 0;
                while (prefix < max_prefix &&
                       stream[previous.off + prefix] == stream[current.off + prefix])
                    ++prefix;
                const size_t suffix = current.len - prefix;
                const size_t tag_bytes = FrontTagSize(prefix, suffix);
                if (!can_append(payload.size(), tag_bytes) ||
                    !can_append(payload.size() + tag_bytes, suffix)) {
                    if (hit_size_limit != nullptr) *hit_size_limit = true;
                    return false;
                }
                AppendFrontTag(payload, prefix, suffix);
                payload.insert(payload.end(), stream + current.off + prefix,
                               stream + current.off + current.len);
                previous = current;
            }
        }
    }

    const uint8_t offset_width = payload.size() <= UINT16_MAX ? 2 : 4;
    const uint64_t total = kHeaderBytes +
                           static_cast<uint64_t>(offset_width) * offsets.size() +
                           payload.size();
    if (total > std::numeric_limits<size_t>::max() ||
        total > encoded_size_limit) {
        if (hit_size_limit != nullptr) *hit_size_limit = true;
        return false;
    }
    encoded->clear();
    encoded->reserve(static_cast<size_t>(total));
    encoded->insert(encoded->end(), kRestartFenceMagic.begin(),
                    kRestartFenceMagic.end());
    encoded->push_back(kRestartFenceVersion);
    encoded->push_back(static_cast<uint8_t>(mode));
    AppendU16(*encoded, kRestartFenceInterval);
    AppendU32(*encoded, expected_separators);
    AppendU32(*encoded, static_cast<uint32_t>(offsets.size()));
    encoded->push_back(offset_width);
    encoded->push_back(0);
    encoded->push_back(0);
    encoded->push_back(0);
    for (uint32_t offset : offsets) {
        if (offset_width == 2)
            AppendU16(*encoded, static_cast<uint16_t>(offset));
        else
            AppendU32(*encoded, offset);
    }
    encoded->insert(encoded->end(), payload.begin(), payload.end());
    return encoded->size() == total;
}

// Return the ordinal of the valid base page selected by the separator
// predecessor search. Separator i is the first key of valid page i+1, so the
// first separator strictly greater than the query names candidate page ordinal
// i. Equality advances to the next page, matching the legacy walk exactly.
template <typename ByteContainer>
inline std::optional<uint32_t> FindRestartFencePageOrdinal(
    const ByteContainer& blob, const std::vector<uint8_t>& key,
    uint64_t* separators_compared = nullptr) {
    using namespace fence_restart_detail;
    Header header;
    if (!ParseHeader(blob, &header)) return std::nullopt;
    uint64_t compared = 0;

    uint32_t low = 0, high = header.restarts;
    while (low < high) {
        const uint32_t mid = low + (high - low) / 2;
        const uint8_t* first = nullptr;
        size_t first_size = 0;
        if (!FirstKey(blob, header, mid, &first, &first_size)) return std::nullopt;
        ++compared;
        if (Compare(key, first, first_size) < 0)
            high = mid;
        else
            low = mid + 1;
    }
    if (low == 0) {
        if (separators_compared != nullptr) *separators_compared = compared;
        return 0;
    }

    const uint32_t restart = low - 1;
    const uint32_t base = restart * header.interval;
    const uint32_t count = std::min<uint32_t>(header.interval,
                                              header.separators - base);
    size_t off = 0;
    if (!RestartOffset(blob, header, restart, &off)) return std::nullopt;

    if (header.mode == RestartFenceMode::kFixed8Delta) {
        if (off > blob.size() || blob.size() - off < 8) return std::nullopt;
        std::array<uint8_t, 8> current{};
        std::memcpy(current.data(), blob.data() + off, current.size());
        off += current.size();
        uint64_t numeric = LoadBigEndian64(current.data());
        for (uint32_t i = 0; i < count; ++i) {
            ++compared;
            if (Compare(key, current.data(), current.size()) < 0) {
                if (separators_compared != nullptr) *separators_compared = compared;
                return base + i;
            }
            if (i + 1 == count) break;
            uint64_t delta = 0;
            if (!ReadVarint64(blob.data(), blob.size(), &off, &delta) ||
                delta > UINT64_MAX - numeric)
                return std::nullopt;
            numeric += delta;
            StoreBigEndian64(numeric, current.data());
        }
    } else {
        static thread_local std::vector<uint8_t> current;
        uint64_t first_len = 0;
        if (!ReadVarint64(blob.data(), blob.size(), &off, &first_len) ||
            first_len > blob.size() - off)
            return std::nullopt;
        current.assign(blob.begin() + static_cast<ptrdiff_t>(off),
                       blob.begin() + static_cast<ptrdiff_t>(off + first_len));
        off += static_cast<size_t>(first_len);
        for (uint32_t i = 0; i < count; ++i) {
            ++compared;
            if (Compare(key, current.data(), current.size()) < 0) {
                if (separators_compared != nullptr) *separators_compared = compared;
                return base + i;
            }
            if (i + 1 == count) break;
            uint64_t prefix = 0, suffix = 0;
            if (!ReadFrontTag(blob.data(), blob.size(), &off, &prefix,
                              &suffix) ||
                prefix > current.size() || suffix > blob.size() - off ||
                prefix > std::numeric_limits<size_t>::max() - suffix)
                return std::nullopt;
            current.resize(static_cast<size_t>(prefix));
            current.insert(current.end(),
                           blob.begin() + static_cast<ptrdiff_t>(off),
                           blob.begin() + static_cast<ptrdiff_t>(off + suffix));
            off += static_cast<size_t>(suffix);
        }
    }
    if (separators_compared != nullptr) *separators_compared = compared;
    return base + count;
}

template <typename ByteContainer>
inline bool DecodeRestartFence(const ByteContainer& blob,
                               std::vector<uint8_t>* separator_stream) {
    using namespace fence_restart_detail;
    Header header;
    if (separator_stream == nullptr || !ParseHeader(blob, &header)) return false;
    separator_stream->clear();
    for (uint32_t restart = 0; restart < header.restarts; ++restart) {
        const uint32_t base = restart * header.interval;
        const uint32_t count = std::min<uint32_t>(header.interval,
                                                  header.separators - base);
        size_t off = 0;
        if (!RestartOffset(blob, header, restart, &off)) return false;
        if (header.mode == RestartFenceMode::kFixed8Delta) {
            if (off > blob.size() || blob.size() - off < 8) return false;
            std::array<uint8_t, 8> current{};
            std::memcpy(current.data(), blob.data() + off, current.size());
            off += current.size();
            uint64_t numeric = LoadBigEndian64(current.data());
            for (uint32_t i = 0; i < count; ++i) {
                uint8_t length[VARINT_MAX_BYTES];
                const size_t n = EncodeVarint(length, sizeof(length), 8);
                if (n == 0) return false;
                separator_stream->insert(separator_stream->end(), length, length + n);
                separator_stream->insert(separator_stream->end(), current.begin(),
                                         current.end());
                if (i + 1 == count) break;
                uint64_t delta = 0;
                if (!ReadVarint64(blob.data(), blob.size(), &off, &delta) ||
                    delta > UINT64_MAX - numeric)
                    return false;
                numeric += delta;
                StoreBigEndian64(numeric, current.data());
            }
        } else {
            std::vector<uint8_t> current;
            uint64_t first_len = 0;
            if (!ReadVarint64(blob.data(), blob.size(), &off, &first_len) ||
                first_len > blob.size() - off || first_len > UINT32_MAX)
                return false;
            current.assign(blob.begin() + static_cast<ptrdiff_t>(off),
                           blob.begin() + static_cast<ptrdiff_t>(off + first_len));
            off += static_cast<size_t>(first_len);
            for (uint32_t i = 0; i < count; ++i) {
                uint8_t length[VARINT_MAX_BYTES];
                const size_t n = EncodeVarint(length, sizeof(length),
                                              static_cast<uint32_t>(current.size()));
                if (n == 0) return false;
                separator_stream->insert(separator_stream->end(), length, length + n);
                separator_stream->insert(separator_stream->end(), current.begin(),
                                         current.end());
                if (i + 1 == count) break;
                uint64_t prefix = 0, suffix = 0;
                if (!ReadFrontTag(blob.data(), blob.size(), &off, &prefix,
                                  &suffix) ||
                    prefix > current.size() || suffix > blob.size() - off ||
                    prefix > std::numeric_limits<size_t>::max() - suffix)
                    return false;
                current.resize(static_cast<size_t>(prefix));
                current.insert(current.end(),
                               blob.begin() + static_cast<ptrdiff_t>(off),
                               blob.begin() + static_cast<ptrdiff_t>(off + suffix));
                off += static_cast<size_t>(suffix);
            }
        }
    }
    return true;
}

template <typename SelectedBytes>
inline bool BuildFenceBlob(const uint8_t* separator_stream, size_t stream_size,
                           uint32_t separators, int zstd_level,
                           bool restart_mode, SelectedBytes* selected) {
    if (selected == nullptr || (separator_stream == nullptr && stream_size != 0))
        return false;
    const uint8_t empty = 0;
    const void* source = stream_size == 0 ? static_cast<const void*>(&empty)
                                          : static_cast<const void*>(separator_stream);
    const size_t bound = ZSTD_compressBound(stream_size);
    if (bound == 0) return false;

    // Account a conservative upper bound on simultaneous construction memory.
    // Restart mode owns its payload+output, parsed slices, and restart offsets;
    // legacy mode owns one zstd output. This is per active chunk, not retained
    // item-scaled state, and the aggregate peak remains observable.
    uint64_t workspace = restart_mode ? 2 * static_cast<uint64_t>(bound)
                                       : static_cast<uint64_t>(bound);
    if (restart_mode) {
        workspace += static_cast<uint64_t>(separators) *
                     sizeof(fence_restart_detail::SeparatorSlice);
        workspace += static_cast<uint64_t>(
                         (separators + kRestartFenceInterval - 1) /
                         kRestartFenceInterval) * sizeof(uint32_t);
    }
    FenceFormatBuildCounters& stats = FenceFormatBuildStats();
    const uint64_t concurrent =
        stats.build_workspace_current.fetch_add(workspace,
                                                std::memory_order_relaxed) +
        workspace;
    uint64_t prior_peak =
        stats.build_workspace_peak.load(std::memory_order_relaxed);
    while (prior_peak < concurrent &&
           !stats.build_workspace_peak.compare_exchange_weak(
               prior_peak, concurrent, std::memory_order_relaxed,
               std::memory_order_relaxed)) {}
    struct WorkspaceRelease {
        FenceFormatBuildCounters& stats;
        uint64_t bytes;
        ~WorkspaceRelease() {
            stats.build_workspace_current.fetch_sub(bytes,
                                                    std::memory_order_relaxed);
        }
    } workspace_release{stats, workspace};

    stats.chunks_considered.fetch_add(1, std::memory_order_relaxed);
    if (restart_mode) {
        std::vector<uint8_t> restart;
        bool oversize = false;
        if (EncodeRestartFence(separator_stream, stream_size, separators,
                               &restart,
                               std::numeric_limits<size_t>::max(),
                               &oversize)) {
            stats.restart_bytes.fetch_add(restart.size(),
                                          std::memory_order_relaxed);
            stats.restart_selected.fetch_add(1, std::memory_order_relaxed);
            stats.selected_bytes.fetch_add(restart.size(),
                                           std::memory_order_relaxed);
            *selected = std::move(restart);
            return true;
        } else if (oversize) {
            stats.restart_oversize_aborts.fetch_add(1,
                                                    std::memory_order_relaxed);
        } else {
            stats.restart_encode_failures.fetch_add(1, std::memory_order_relaxed);
        }
        return false;
    }

    std::vector<uint8_t> legacy(bound);
    const size_t legacy_size = CompressSeparators(
        legacy.data(), legacy.size(), source, stream_size, zstd_level);
    if (ZSTD_isError(legacy_size)) return false;
    legacy.resize(legacy_size);
    stats.legacy_bytes.fetch_add(legacy.size(), std::memory_order_relaxed);
    stats.legacy_selected.fetch_add(1, std::memory_order_relaxed);
    stats.selected_bytes.fetch_add(legacy.size(), std::memory_order_relaxed);
    *selected = std::move(legacy);
    return true;
}

}  // namespace axiom
