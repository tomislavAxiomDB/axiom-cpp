#include "range_tombstone_codec.h"

#define XXH_INLINE_ALL
#include "xxhash.h"
#include <cstring>
#include <limits>

namespace axiom {
namespace {
constexpr uint8_t kMagic[] = {'A', 'X', 'R', 'D', 'E', 'L', 0, 1};
constexpr size_t kHeader = 32;
constexpr size_t kChecksum = 8;
void Store(uint8_t* out, uint64_t value, size_t size) {
    for (size_t i = 0; i < size; ++i) out[i] = static_cast<uint8_t>(value >> (i * 8));
}
uint64_t Load(const uint8_t* in, size_t size) {
    uint64_t value = 0;
    for (size_t i = 0; i < size; ++i) value |= uint64_t{in[i]} << (i * 8);
    return value;
}
Status Bad() { return Status::Corruption("invalid range-tombstone sidecar"); }
} // namespace

template <class Bytes>
Status EncodeRangeTombstonesImpl(const RangeTombstoneIndex& index,
                                 size_t byte_limit, Bytes* output) {
    if (!output) return Status::InvalidArgument("missing range-sidecar output");
    size_t bytes = kHeader + kChecksum;
    for (size_t i = 0; i < index.size(); ++i) {
        const auto marker = *index.Entry(i);
        for (size_t length : {marker.begin.size(), marker.end.size(),
                             RecordVarint64Size(marker.begin.size()),
                             RecordVarint64Size(marker.end.size()),
                             RecordVarint64Size(marker.sequence)}) {
            if (length > SIZE_MAX - bytes)
                return Status::InvalidArgument("range-sidecar byte count overflows");
            bytes += length;
        }
    }
    if (bytes > byte_limit) return Status::Busy("range-sidecar memory admission exceeded");
    try {
        Bytes next(bytes);
        std::memcpy(next.data(), kMagic, sizeof(kMagic));
        Store(next.data() + 8, 1, 4);
        Store(next.data() + 12, 0, 4);
        Store(next.data() + 16, index.size(), 8);
        Store(next.data() + 24, bytes - kHeader - kChecksum, 8);
        size_t position = kHeader;
        const auto varint = [&](uint64_t value) {
            position += EncodeVarint64(next.data() + position, bytes - position, value);
        };
        for (size_t i = 0; i < index.size(); ++i) {
            const auto marker = *index.Entry(i);
            varint(marker.begin.size());
            if (!marker.begin.empty())
                std::memcpy(next.data() + position, marker.begin.data(), marker.begin.size());
            position += marker.begin.size();
            varint(marker.end.size());
            std::memcpy(next.data() + position, marker.end.data(), marker.end.size());
            position += marker.end.size();
            varint(marker.sequence);
        }
        Store(next.data() + position, XXH3_64bits(next.data(), position), kChecksum);
        *output = std::move(next);
        return Status::OK();
    } catch (const std::bad_alloc&) {
        return Status::Busy("range-sidecar allocation failed");
    }
}

Status EncodeRangeTombstones(const RangeTombstoneIndex& index,
                             size_t byte_limit, std::vector<uint8_t>* output) {
    return EncodeRangeTombstonesImpl(index, byte_limit, output);
}
Status EncodeRangeTombstones(const RangeTombstoneIndex& index,
                             size_t byte_limit, RangeTombstoneBytes* output) {
    return EncodeRangeTombstonesImpl(index, byte_limit, output);
}

Status DecodeRangeTombstones(Slice encoded, size_t byte_limit,
                             RangeTombstoneIndex* output) {
    if (!output) return Status::InvalidArgument("missing range-index output");
    if (!encoded.valid() || encoded.size() < kHeader + kChecksum) return Bad();
    const auto* bytes = reinterpret_cast<const uint8_t*>(encoded.data());
    const size_t limit = encoded.size() - kChecksum;
    const uint64_t count = Load(bytes + 16, 8);
    if (std::memcmp(bytes, kMagic, sizeof(kMagic)) != 0 || Load(bytes + 8, 4) != 1 ||
        Load(bytes + 12, 4) != 0 || Load(bytes + 24, 8) != limit - kHeader ||
        count > UINT32_MAX || count > (limit - kHeader) / 4 ||
        Load(bytes + limit, kChecksum) != XXH3_64bits(bytes, limit)) return Bad();
    if (count > byte_limit / sizeof(RangeTombstoneView))
        return Status::Busy("range decoding exceeds memory admission");
    const size_t view_bytes = static_cast<size_t>(count) * sizeof(RangeTombstoneView);
    try {
        RangeTombstoneViews markers;
        markers.reserve(static_cast<size_t>(count));
        size_t position = kHeader;
        const auto varint = [&](uint64_t& value) {
            if (position >= limit) return false;
            const auto decoded = DecodeVarint64(bytes + position, limit - position);
            // Reject alternate encodings so one logical image has a canonical
            // length representation and corruption cannot consume padding.
            if (decoded.second == 0 || decoded.second != RecordVarint64Size(decoded.first))
                return false;
            value = decoded.first;
            position += decoded.second;
            return true;
        };
        const auto endpoint = [&](Slice& key) {
            uint64_t length = 0;
            if (!varint(length) || length > UINT32_MAX || length > limit - position) return false;
            key = Slice(bytes + position, static_cast<size_t>(length));
            position += static_cast<size_t>(length);
            return true;
        };
        for (uint64_t i = 0; i < count; ++i) {
            RangeTombstoneView marker;
            if (!endpoint(marker.begin) || !endpoint(marker.end) || !varint(marker.sequence) ||
                marker.sequence > kMaxRecordSequence || marker.begin.compare(marker.end) >= 0)
                return Bad();
            if (!markers.empty()) {
                const auto& previous = markers.back();
                const int begin = previous.begin.compare(marker.begin);
                if (begin > 0 || (begin == 0 &&
                    (previous.sequence < marker.sequence ||
                     (previous.sequence == marker.sequence &&
                      previous.end.compare(marker.end) > 0)))) return Bad();
            }
            markers.push_back(marker);
        }
        if (position != limit) return Bad();
        auto status = RangeTombstoneIndex::Build(markers, byte_limit - view_bytes, output);
        return status.IsInvalidArgument() ? Bad() : status;
    } catch (const std::bad_alloc&) {
        return Status::Busy("range decoding allocation failed");
    }
}

Status RangeTombstoneImage::Create(RangeTombstoneIndex&& index,
                                    size_t workspace_limit, Ptr* output) {
    if (!output) return Status::InvalidArgument("missing range-image output");
    if (index.empty()) {
        output->reset();
        return Status::OK();
    }
    RangeTombstoneBytes encoded;
    auto status = EncodeRangeTombstones(index, workspace_limit, &encoded);
    if (!status.ok()) return status;
    try {
        auto next = std::allocate_shared<RangeTombstoneImage>(
            TrackedHeapAllocator<RangeTombstoneImage, TrackedHeapTag::kRangeTombstones>{});
        next->encoded_bytes_ = encoded.size();
        next->checksum_ = Load(encoded.data() + encoded.size() - kChecksum, kChecksum);
        next->index_ = std::move(index);
        *output = std::move(next);
        return Status::OK();
    } catch (const std::bad_alloc&) {
        return Status::Busy("range-image ownership allocation failed");
    }
}

Status RangeTombstoneImage::Decode(Slice encoded, size_t byte_limit, Ptr* output) {
    if (!output) return Status::InvalidArgument("missing range-image output");
    RangeTombstoneIndex index;
    auto status = DecodeRangeTombstones(encoded, byte_limit, &index);
    if (!status.ok()) return status;
    if (index.empty()) {
        output->reset();
        return Status::OK();
    }
    try {
        auto next = std::allocate_shared<RangeTombstoneImage>(
            TrackedHeapAllocator<RangeTombstoneImage, TrackedHeapTag::kRangeTombstones>{});
        next->encoded_bytes_ = encoded.size();
        next->checksum_ = Load(reinterpret_cast<const uint8_t*>(encoded.data()) +
                              encoded.size() - kChecksum, kChecksum);
        next->index_ = std::move(index);
        *output = std::move(next);
        return Status::OK();
    } catch (const std::bad_alloc&) {
        return Status::Busy("range-image ownership allocation failed");
    }
}

Status MergeRangeTombstoneImages(const std::vector<RangeTombstoneSource>& sources,
                                 size_t byte_limit, uint64_t keep_from,
                                 RangeTombstoneImage::Ptr* output) {
    if (!output) return Status::InvalidArgument("missing merged range image");
    size_t count = 0, endpoints = 0;
    for (const auto& source : sources) {
        if (!source.index || source.sequence_base > kMaxRecordSequence ||
            source.index->MaxSequence() > kMaxRecordSequence - source.sequence_base)
            return Status::InvalidArgument("invalid range source sequence base");
        for (size_t i = 0; i < source.index->size(); ++i) {
            const auto marker = *source.index->Entry(i);
            if (marker.sequence + source.sequence_base < keep_from) continue;
            if (count == UINT32_MAX || marker.begin.size() > SIZE_MAX - endpoints)
                return Status::InvalidArgument("merged ranges overflow");
            ++count;
            endpoints += marker.begin.size();
            if (marker.end.size() > SIZE_MAX - endpoints)
                return Status::InvalidArgument("merged endpoints overflow");
            endpoints += marker.end.size();
        }
    }
    if (count == 0) {
        output->reset();
        return Status::OK();
    }
    const auto index_bytes = RangeTombstoneIndex::RequiredBytes(count, endpoints);
    if (!index_bytes || *index_bytes > byte_limit ||
        count > (byte_limit - *index_bytes) / sizeof(RangeTombstoneView))
        return Status::Busy("merged range image exceeds memory admission");
    try {
        RangeTombstoneIndex index;
        {
            RangeTombstoneViews markers;
            markers.reserve(count);
            for (const auto& source : sources)
                for (size_t i = 0; i < source.index->size(); ++i) {
                    auto marker = *source.index->Entry(i);
                    marker.sequence += source.sequence_base;
                    if (marker.sequence >= keep_from) markers.push_back(marker);
                }
            const auto status = RangeTombstoneIndex::Build(markers,
                byte_limit - count * sizeof(RangeTombstoneView), &index);
            if (!status.ok()) return status;
        }
        return RangeTombstoneImage::Create(std::move(index), byte_limit - *index_bytes, output);
    } catch (const std::bad_alloc&) {
        return Status::Busy("merged range image allocation failed");
    }
}

} // namespace axiom
