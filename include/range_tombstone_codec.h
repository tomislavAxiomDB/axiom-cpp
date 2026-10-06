#pragma once

#include "range_tombstone_index.h"
#include <vector>

namespace axiom {

using RangeTombstoneBytes =
    TrackedHeapVector<uint8_t, TrackedHeapTag::kRangeTombstoneIo>;

// Portable .rdel image: magic[8], version u32, reserved u32, count u64,
// payload bytes u64 (all little-endian), then records, then XXH3 u64 over
// header and payload. A record contains begin length/bytes, end length/bytes,
// and sequence, with MSB-first varints matching typed records.
// Encoding/decoding failure preserves the existing output object.
Status EncodeRangeTombstones(const RangeTombstoneIndex& index,
                             size_t byte_limit, std::vector<uint8_t>* output);
Status EncodeRangeTombstones(const RangeTombstoneIndex& index,
                             size_t byte_limit, RangeTombstoneBytes* output);

// The input is borrowed. byte_limit bounds new descriptors/endpoints and the
// temporary view array; the caller accounts for its input and existing output.
Status DecodeRangeTombstones(Slice encoded, size_t byte_limit,
                             RangeTombstoneIndex* output);

// Immutable, shared ownership for memtable/run publication. Its reference is
// derived from the canonical sidecar, so a recycled bucket name cannot silently
// attach another incarnation's ranges. Endpoint/index allocations and the shared
// owner are charged to kRangeTombstones; codec workspaces have their own ledger.
class RangeTombstoneImage {
public:
    using Ptr = std::shared_ptr<const RangeTombstoneImage>;
    // The existing index remains the caller's charge. workspace_limit covers
    // the temporary encoded image; failure preserves both index and output.
    static Status Create(RangeTombstoneIndex&& index, size_t workspace_limit,
                         Ptr* output);
    // Input bytes are borrowed; the limit covers decoded descriptors/endpoints
    // and decode workspace, just as DecodeRangeTombstones does.
    static Status Decode(Slice encoded, size_t byte_limit, Ptr* output);

    const RangeTombstoneIndex& index() const { return index_; }
    uint64_t count() const { return index_.size(); }
    uint64_t encoded_bytes() const { return encoded_bytes_; }
    uint64_t checksum() const { return checksum_; }
    bool SameReference(const RangeTombstoneImage& other) const {
        return count() == other.count() && encoded_bytes_ == other.encoded_bytes_ &&
               checksum_ == other.checksum_;
    }

private:
    RangeTombstoneIndex index_;
    uint64_t encoded_bytes_ = 0;
    uint64_t checksum_ = 0;
};

struct RangeTombstoneSource {
    const RangeTombstoneIndex* index = nullptr;
    uint64_t sequence_base = 0;
};
// Borrow source endpoints while constructing one owned absolute-sequence
// image. The caller retains sources and budgets their memory separately.
// keep_from is inclusive; a compactor may use it only after proving GC safe.
Status MergeRangeTombstoneImages(const std::vector<RangeTombstoneSource>& sources,
                                 size_t byte_limit, uint64_t keep_from,
                                 RangeTombstoneImage::Ptr* output);

} // namespace axiom
