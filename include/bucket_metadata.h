#ifndef BUCKET_METADATA_H
#define BUCKET_METADATA_H

#include "physical_run_files.h"
#include "byte_key_order.h"

#include <atomic>   // FenceCounters: fence-resolution hit/miss/walk accounting
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <climits>
#include <cstdlib>
#include <string>
#include <vector>
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <memory>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <zstd.h>
#include "fence_restart.h"
#include "varint.h"
#include "range_tombstone_codec.h"

namespace axiom {

class PhysicalRunFiles;
class PhysicalRunView;

enum class BucketMetadataAllocationKind : uint8_t {
    kGeneral = 0,
    kFenceImage,
};

// Exact glibc-side footprint of every live BucketMetadata-owned allocation,
// including unpublished compaction inputs and output/seal snapshots.  The
// published fence ledger alone cannot see those transient duplicate objects.
struct BucketMetadataHeapStats {
    // False for replacement allocators: chunk fields are unavailable/zero.
    // Requested and usable allocation bytes remain exact.
    bool glibc_chunk_bytes_available = false;
    uint64_t current_requested_bytes = 0;
    uint64_t current_usable_bytes = 0;
    uint64_t current_chunk_bytes = 0;
    uint64_t peak_requested_bytes = 0;
    uint64_t peak_usable_bytes = 0;
    uint64_t peak_chunk_bytes = 0;
    uint64_t current_allocations = 0;
    uint64_t peak_allocations = 0;
    uint64_t allocation_calls = 0;
    uint64_t deallocation_calls = 0;
    uint64_t current_fence_image_requested_bytes = 0;
    uint64_t current_fence_image_usable_bytes = 0;
    uint64_t current_fence_image_chunk_bytes = 0;
    uint64_t peak_fence_image_requested_bytes = 0;
    uint64_t peak_fence_image_usable_bytes = 0;
    uint64_t peak_fence_image_chunk_bytes = 0;
    uint64_t current_fence_images = 0;
    uint64_t peak_fence_images = 0;
    uint64_t fence_image_allocation_calls = 0;
    uint64_t fence_image_deallocation_calls = 0;
};

void RecordBucketMetadataAllocation(void* pointer,
                                    uint64_t requested_bytes,
                                    BucketMetadataAllocationKind kind =
                                        BucketMetadataAllocationKind::kGeneral) noexcept;
void RecordBucketMetadataDeallocation(void* pointer,
                                      uint64_t requested_bytes,
                                      BucketMetadataAllocationKind kind =
                                          BucketMetadataAllocationKind::kGeneral) noexcept;
BucketMetadataHeapStats GetBucketMetadataHeapStats() noexcept;

template <typename T>
class BucketMetadataAllocator {
public:
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal = std::true_type;

    BucketMetadataAllocator() noexcept = default;
    template <typename U>
    BucketMetadataAllocator(const BucketMetadataAllocator<U>&) noexcept {}

    [[nodiscard]] T* allocate(std::size_t count) {
        T* pointer = std::allocator<T>{}.allocate(count);
        RecordBucketMetadataAllocation(
            pointer, static_cast<uint64_t>(count) * sizeof(T));
        return pointer;
    }

    void deallocate(T* pointer, std::size_t count) noexcept {
        RecordBucketMetadataDeallocation(
            pointer, static_cast<uint64_t>(count) * sizeof(T));
        std::allocator<T>{}.deallocate(pointer, count);
    }

    template <typename U>
    struct rebind {
        using other = BucketMetadataAllocator<U>;
    };
};

template <typename T, typename U>
bool operator==(const BucketMetadataAllocator<T>&,
                const BucketMetadataAllocator<U>&) noexcept {
    return true;
}

template <typename T, typename U>
bool operator!=(const BucketMetadataAllocator<T>&,
                const BucketMetadataAllocator<U>&) noexcept {
    return false;
}

template <typename T>
class BucketMetadataVector
    : public std::vector<T, BucketMetadataAllocator<T>> {
    using Base = std::vector<T, BucketMetadataAllocator<T>>;

public:
    using Base::Base;
    using Base::operator=;

    BucketMetadataVector() = default;
    BucketMetadataVector(const BucketMetadataVector&) = default;
    BucketMetadataVector(BucketMetadataVector&&) noexcept = default;
    BucketMetadataVector& operator=(const BucketMetadataVector&) = default;
    BucketMetadataVector& operator=(BucketMetadataVector&&) noexcept = default;

    template <typename OtherAllocator>
    BucketMetadataVector(const std::vector<T, OtherAllocator>& other)
        : Base(other.begin(), other.end()) {}

    template <typename OtherAllocator>
    BucketMetadataVector(std::vector<T, OtherAllocator>&& other)
        : Base(std::make_move_iterator(other.begin()),
               std::make_move_iterator(other.end())) {}

    template <typename OtherAllocator>
    BucketMetadataVector& operator=(
        const std::vector<T, OtherAllocator>& other) {
        this->assign(other.begin(), other.end());
        return *this;
    }

    template <typename OtherAllocator>
    BucketMetadataVector& operator=(std::vector<T, OtherAllocator>&& other) {
        this->assign(std::make_move_iterator(other.begin()),
                     std::make_move_iterator(other.end()));
        return *this;
    }
};

template <typename T, typename U, typename OtherAllocator,
          std::enable_if_t<
              !std::is_same_v<T, U> ||
              !std::is_same_v<OtherAllocator,
                              BucketMetadataAllocator<T>>, int> = 0>
bool operator==(const BucketMetadataVector<T>& lhs,
                const std::vector<U, OtherAllocator>& rhs) {
    return lhs.size() == rhs.size() &&
           std::equal(lhs.begin(), lhs.end(), rhs.begin(),
                      [](const auto& a, const auto& b) { return a == b; });
}

template <typename T, typename U, typename OtherAllocator,
          std::enable_if_t<
              !std::is_same_v<T, U> ||
              !std::is_same_v<OtherAllocator,
                              BucketMetadataAllocator<T>>, int> = 0>
bool operator==(const std::vector<U, OtherAllocator>& lhs,
                const BucketMetadataVector<T>& rhs) {
    return rhs == lhs;
}

template <typename T, typename U, typename OtherAllocator,
          std::enable_if_t<
              !std::is_same_v<T, U> ||
              !std::is_same_v<OtherAllocator,
                              BucketMetadataAllocator<T>>, int> = 0>
bool operator!=(const BucketMetadataVector<T>& lhs,
                const std::vector<U, OtherAllocator>& rhs) {
    return !(lhs == rhs);
}

template <typename T, typename U, typename OtherAllocator,
          std::enable_if_t<
              !std::is_same_v<T, U> ||
              !std::is_same_v<OtherAllocator,
                              BucketMetadataAllocator<T>>, int> = 0>
bool operator!=(const std::vector<U, OtherAllocator>& lhs,
                const BucketMetadataVector<T>& rhs) {
    return !(lhs == rhs);
}

using BucketMetadataBytes = BucketMetadataVector<uint8_t>;
using BucketMetadataRange =
    std::pair<BucketMetadataBytes, BucketMetadataBytes>;
using BucketMetadataRanges = BucketMetadataVector<BucketMetadataRange>;

// Immutable fence images are copied into several progressive metadata
// snapshots while a compaction is sealing. One allocation contains an 8-byte
// intrusive owner immediately followed by the encoded image. Sharing it is
// safe (published metadata never mutates), prevents every snapshot from
// duplicating the dominant metadata payload, and avoids a separate ownership
// allocation. Mutating access detaches, preserving the construction and
// corruption-test API.
class SharedFenceBytes {
    struct Storage;

public:
    using value_type = uint8_t;
    using size_type = size_t;
    using iterator = uint8_t*;
    using const_iterator = const uint8_t*;

    SharedFenceBytes() noexcept = default;

    explicit SharedFenceBytes(size_t count) {
        storage_ = MakeFilledStorage(count, uint8_t{0});
    }

    SharedFenceBytes(size_t count, uint8_t value) {
        storage_ = MakeFilledStorage(count, value);
    }

    template <typename InputIt,
              std::enable_if_t<!std::is_integral_v<InputIt>, int> = 0>
    SharedFenceBytes(InputIt first, InputIt last) {
        assign(first, last);
    }

    SharedFenceBytes(std::initializer_list<uint8_t> bytes) {
        assign(bytes.begin(), bytes.end());
    }

    SharedFenceBytes(const SharedFenceBytes& other) noexcept
        : storage_(other.storage_) {
        Retain(storage_);
    }

    SharedFenceBytes(SharedFenceBytes&& other) noexcept
        : storage_(other.storage_) {
        other.storage_ = nullptr;
    }

    SharedFenceBytes& operator=(const SharedFenceBytes& other) noexcept {
        Storage* next = other.storage_;
        Retain(next);
        Release(storage_);
        storage_ = next;
        return *this;
    }

    SharedFenceBytes& operator=(SharedFenceBytes&& other) noexcept {
        if (this == &other) return *this;
        Release(storage_);
        storage_ = other.storage_;
        other.storage_ = nullptr;
        return *this;
    }

    ~SharedFenceBytes() { Release(storage_); }

    template <typename Allocator>
    SharedFenceBytes& operator=(const std::vector<uint8_t, Allocator>& bytes) {
        assign(bytes.begin(), bytes.end());
        return *this;
    }

    template <typename Allocator>
    SharedFenceBytes& operator=(std::vector<uint8_t, Allocator>&& bytes) {
        Reset(MakeStorage(bytes.data(), bytes.size()));
        return *this;
    }

    SharedFenceBytes& operator=(std::initializer_list<uint8_t> bytes) {
        assign(bytes.begin(), bytes.end());
        return *this;
    }

    size_t size() const noexcept {
        return storage_ != nullptr ? storage_->size : 0;
    }

    size_t capacity() const noexcept { return size(); }

    bool empty() const noexcept { return size() == 0; }

    const uint8_t* data() const noexcept {
        return Payload(storage_);
    }

    uint8_t* data() {
        Detach();
        return Payload(storage_);
    }

    const_iterator begin() const noexcept { return data(); }
    const_iterator end() const noexcept {
        const uint8_t* first = data();
        return first == nullptr ? nullptr : first + size();
    }
    iterator begin() { return data(); }
    iterator end() {
        uint8_t* first = data();
        return first == nullptr ? nullptr : first + size();
    }

    const uint8_t& operator[](size_t index) const noexcept {
        return Payload(storage_)[index];
    }

    uint8_t& operator[](size_t index) {
        Detach();
        return Payload(storage_)[index];
    }

    void clear() noexcept { Reset(nullptr); }

    void resize(size_t count) { resize(count, uint8_t{0}); }

    void resize(size_t count, uint8_t value) {
        if (count == 0) {
            clear();
            return;
        }
        if (count == size()) return;
        Storage* replacement = MakeFilledStorage(count, value);
        const size_t retained = std::min(count, size());
        if (retained != 0)
            std::memcpy(Payload(replacement),
                        Payload(storage_),
                        retained);
        Reset(replacement);
    }

    template <typename InputIt,
              std::enable_if_t<!std::is_integral_v<InputIt>, int> = 0>
    void assign(InputIt first, InputIt last) {
        std::vector<uint8_t> bytes(first, last);
        Reset(MakeStorage(bytes.data(), bytes.size()));
    }

    void swap(SharedFenceBytes& other) noexcept {
        std::swap(storage_, other.storage_);
    }

    friend bool operator==(const SharedFenceBytes& lhs,
                           const SharedFenceBytes& rhs) noexcept {
        return lhs.size() == rhs.size() &&
               (lhs.empty() ||
                std::memcmp(lhs.data(), rhs.data(), lhs.size()) == 0);
    }

    friend bool operator!=(const SharedFenceBytes& lhs,
                           const SharedFenceBytes& rhs) noexcept {
        return !(lhs == rhs);
    }

    template <typename Allocator>
    friend bool operator==(const SharedFenceBytes& lhs,
                           const std::vector<uint8_t, Allocator>& rhs) {
        return lhs.size() == rhs.size() &&
               (lhs.empty() ||
                std::memcmp(lhs.data(), rhs.data(), lhs.size()) == 0);
    }

    template <typename Allocator>
    friend bool operator!=(const SharedFenceBytes& lhs,
                           const std::vector<uint8_t, Allocator>& rhs) {
        return !(lhs == rhs);
    }

    template <typename Allocator>
    friend bool operator==(const std::vector<uint8_t, Allocator>& lhs,
                           const SharedFenceBytes& rhs) {
        return rhs == lhs;
    }

    template <typename Allocator>
    friend bool operator!=(const std::vector<uint8_t, Allocator>& lhs,
                           const SharedFenceBytes& rhs) {
        return !(rhs == lhs);
    }

    // Requested bytes attributed to the exact bucket-metadata ledger for the
    // unique owner and its payload. Copies deliberately report the same
    // allocation; physical ownership sums must de-duplicate by identity.
    size_t tracked_requested_bytes() const noexcept {
        return storage_ == nullptr
            ? 0
            : AllocationUnits(storage_->size) * sizeof(AllocationUnit);
    }

    const void* storage_identity() const noexcept { return storage_; }

private:
    struct Storage {
        explicit Storage(uint32_t payload_size) noexcept
            : references(1), size(payload_size) {}

        std::atomic<uint32_t> references;
        uint32_t size;
    };
    static_assert(sizeof(Storage) == 8,
                  "shared fence allocation header must stay compact");

    using AllocationUnit = uint64_t;

    static size_t AllocationUnits(uint32_t payload_size) noexcept {
        constexpr size_t unit = sizeof(AllocationUnit);
        const size_t bytes = sizeof(Storage) + payload_size;
        return (bytes + unit - 1) / unit;
    }

    static Storage* AllocateStorage(size_t payload_size) {
        if (payload_size == 0) return nullptr;
        if (payload_size > UINT32_MAX)
            throw std::length_error("fence image exceeds 32-bit size");
        const uint32_t size32 = static_cast<uint32_t>(payload_size);
        const size_t units = AllocationUnits(size32);
        std::allocator<AllocationUnit> allocator;
        AllocationUnit* allocation = allocator.allocate(units);
        RecordBucketMetadataAllocation(
            allocation, units * sizeof(AllocationUnit),
            BucketMetadataAllocationKind::kFenceImage);
        return ::new (static_cast<void*>(allocation)) Storage(size32);
    }

    static uint8_t* Payload(Storage* storage) noexcept {
        return storage == nullptr
            ? nullptr
            : reinterpret_cast<uint8_t*>(storage) + sizeof(Storage);
    }

    static const uint8_t* Payload(const Storage* storage) noexcept {
        return storage == nullptr
            ? nullptr
            : reinterpret_cast<const uint8_t*>(storage) + sizeof(Storage);
    }

    static Storage* MakeStorage(const uint8_t* bytes, size_t size) {
        Storage* storage = AllocateStorage(size);
        if (storage != nullptr) std::memcpy(Payload(storage), bytes, size);
        return storage;
    }

    static Storage* MakeFilledStorage(size_t size, uint8_t value) {
        Storage* storage = AllocateStorage(size);
        if (storage != nullptr) std::memset(Payload(storage), value, size);
        return storage;
    }

    static void Retain(Storage* storage) noexcept {
        if (storage == nullptr) return;
        if (storage->references.fetch_add(1, std::memory_order_relaxed) ==
            UINT32_MAX) {
            std::abort();
        }
    }

    static void Release(Storage* storage) noexcept {
        if (storage == nullptr) return;
        if (storage->references.fetch_sub(1, std::memory_order_acq_rel) != 1)
            return;
        const size_t units = AllocationUnits(storage->size);
        storage->~Storage();
        RecordBucketMetadataDeallocation(
            storage, units * sizeof(AllocationUnit),
            BucketMetadataAllocationKind::kFenceImage);
        std::allocator<AllocationUnit> allocator;
        allocator.deallocate(
            reinterpret_cast<AllocationUnit*>(storage), units);
    }

    void Reset(Storage* storage) noexcept {
        Release(storage_);
        storage_ = storage;
    }

    void Detach() {
        if (storage_ == nullptr ||
            storage_->references.load(std::memory_order_acquire) == 1)
            return;
        Storage* detached = MakeStorage(Payload(storage_), storage_->size);
        Release(storage_);
        storage_ = detached;
    }

    Storage* storage_ = nullptr;
};

// Chunk entry for hierarchical binary search
// Each chunk represents a contiguous range of pages with non-overlapping key ranges
struct ChunkEntry {
    // Page range (inclusive start, exclusive end)
    uint64_t start_page_index = 0;
    uint64_t end_page_index = 0;

    // Exclusive page limit for a record whose key began in this chunk. A
    // partial compaction snapshot can close its fence range at page N while
    // the final record's value tail occupies durable page N. Such a page is
    // continuation-readable but must not become a fence page for new keys.
    // Zero is the legacy encoding and falls back to the run-wide extent.
    uint64_t readable_end_page_index = 0;
    
    // Number of separators in this chunk (for metadata reporting without decompression)
    uint32_t num_separators = 0;
    
    // Compressed chunk data (zstd-compressed separators within this chunk).
    // The immutable owner has the authoritative length and is shared by
    // progressive snapshots; retaining another size_t here would waste eight
    // bytes per resident chunk and could disagree with it.
    SharedFenceBytes compressed_data;
};
static_assert(sizeof(ChunkEntry) == 40,
              "ChunkEntry resident layout changed unexpectedly");

// Independent of the fence image: progressive compaction may retain this
// compact snapshot after releasing or replacing its original metadata. Index
// by SST ordinal, never by the numeric (possibly sparse) physical SST ID.
struct SstableReadExtent {
    uint64_t sstable_id = 0;
    uint64_t minimum_pages = 0;
};
using SstableReadExtents = BucketMetadataVector<SstableReadExtent>;

// Bucket metadata: in-memory representation of bucket metadata files
struct BucketMetadata {
    std::string bucket_id;
    uint64_t bucket_number = 0;
    // Zero preserves legacy names; modern physical identities never follow a
    // recycled routing slot. Shared fragments/prefix views retain this number.
    uint64_t file_number = 0;
    // Process-local physical ownership. Publication creates a fresh bounded
    // view; copying an immutable image shares its existing read lease.
    std::shared_ptr<PhysicalRunFiles> physical_files;
    std::shared_ptr<PhysicalRunView> physical_view;
    uint32_t record_format = 1;
    uint32_t page_format = 1;
    uint32_t checksum_kind = 0;
    uint64_t record_base_seq = 0;
    uint64_t record_max_seq = 0;
    // Upper bound for point records only. The run envelope also includes range
    // markers, which cannot establish the age of the points they delete.
    // Unknown in older metadata; readers conservatively use record_max_seq.
    uint64_t point_max_seq = UINT64_MAX;
    uint32_t has_point_deletions = 0;
    // One route still names each distinct key. This flag only enables seeking
    // back to the first record of a retained version group during compaction.
    uint32_t has_multi_versions = 0;
    uint32_t has_merge_operands = 0;
    // Shared by immutable publication snapshots. Marker-only runs may have no
    // SST pages; their committed metadata still owns this range coverage.
    RangeTombstoneImage::Ptr range_tombstones;

    // Process-local identity of this live bucket incarnation.  SST
    // pathnames are recyclable: compaction can atomically replace a sealed
    // file at the same bucket/SST name, and bucket IDs themselves are reused.
    // The read-side FD cache therefore keys by this incarnation as well as the
    // full SST id.  It is deliberately not persisted; the first publication of
    // a live run assigns it, and progressive metadata snapshots inherit it.
    // Readers holding a retired shared_ptr retain the prior incarnation and
    // may safely finish through its still-open, possibly unlinked inode.
    uint64_t fd_cache_incarnation = 0;

    // In-memory publication authority for an unregistered compaction output.
    // Its merged contents inherit the inputs' sequence frontier; publication
    // time does NOT make them newer than an unrelated flush. Never persisted:
    // after terminal commit/recovery the marker supplies the same authority.
    std::optional<uint64_t> pending_compaction_max_seq;
    // Captured with publication, so legacy records and scan run ordering do
    // not consult a routing ID after it has been recycled by compaction.
    uint64_t published_max_seq = 0;
    
    // Prefix length for this bucket (2, 3, or 4 bytes)
    // Determined from filename or metadata
    size_t prefix_length = 2;
    
    // Flat array: all fence pointer data, tightly packed
    // Entry size = prefix_length + 4 bytes (prefix_bytes + 3-byte diff_depth + 1-byte differentiator)
    // Format per entry: [prefix_bytes...] [diff_depth_high] [diff_depth_mid] [diff_depth_low] [differentiator]
    BucketMetadataBytes fence_pointers_raw;
    
    // Valid pages bitmap: 1 bit per page, 8 pages per byte
    BucketMetadataBytes valid_pages_bitmap;
    
    // Old stuff - likely to be deleted
    // // Prefix lengths: 2 bits per page, packed (4 pages per byte)
    // // Format: Each pair of bytes encodes 8 pages
    // //   - First byte (pl_v1): pages 0-3 (2 bits each)
    // //   - Second byte (pl_v2): pages 4-7 (2 bits each)
    // // Values: 0, 1, 2, or 3 (representing prefix lengths)
    // std::vector<uint8_t> prefix_lengths;
    
    // SSTable IDs in this bucket (sorted)
    BucketMetadataVector<uint64_t> sstable_ids;

    // True when the first live SST begins with the continuation of a record
    // whose first bytes were in an incrementally retired predecessor SST.
    // Readers of a compacted suffix use the first-page continuation header to
    // skip that tail.  Ordinary runs start at a record-complete boundary.
    bool leading_partial = false;
    
    // Inter-chunk separators (uncompressed, for top-level binary search)
    // Each separator is the minimal key that separates one chunk from the next
    // Format: [varint(length)][separator_bytes] for each separator
    BucketMetadataVector<BucketMetadataBytes> chunk_separators;
    
    // Chunks for hierarchical binary search
    // Built from page metadata to enable efficient key lookups
    BucketMetadataVector<ChunkEntry> chunks;

private:
    // Derived once at the metadata publication boundary, immediately before
    // the object becomes immutable. These are process-local and deliberately
    // absent from .rmeta: recovery derives them from the durable chunk image.
    // A nonzero readable extent also validates the separate fence extent,
    // which may be smaller because a final record continues onto another page.
    // Zero retains the exact fallback for unpublished builders and empty runs.
    uint64_t cached_num_pages_ = 0;
    uint64_t cached_fence_pages_ = 0;
    uint64_t cached_data_pages_ = 0;

public:

    // Exact key intervals covered by a partial, durably published compaction
    // output. One interval advances per merge partition. Persisted in .rmeta
    // so bottom-tier redirects can be reconstructed after a crash.
    BucketMetadataRanges published_key_ranges;

    // Metadata address slots per SSTable. Interior SSTs can be shorter, e.g.
    // at partition boundaries; their unused ordinal addresses are holes.
    static constexpr size_t PAGES_PER_SSTABLE = 16384;

    // Build a caller-owned snapshot of committed minimum physical extents.
    // A chunk requires [start,max(end,readable_end)); a legacy readable zero
    // therefore requires its fence extent. Gaps and overlapping continuation
    // tails are permitted, and no unreferenced physical tail is rejected.
    // The result has one entry per sstable_ids ordinal (0..16384 pages each),
    // uses O(SSTs) accounted storage and O(chunks + SSTs) work, and never pins
    // fence bytes. Malformed ranges return EILSEQ; output is unchanged on error.
    // Unchunked in-memory flat fences return operation_not_supported: their
    // padded address space does not prove physical file lengths. All active
    // persisted formats are chunked, including legacy readable_end == 0.
    std::error_code BuildSstableReadExtents(SstableReadExtents* out) const;
    
    // Get entry size: prefix_length + 4 bytes
    size_t entry_size() const {
        return prefix_length + 4;
    }
    
    // Get offset into fence_pointers_raw for a given page
    size_t get_fence_pointer_offset(size_t page_index) const {
        return page_index * entry_size();
    }
    
    // Get prefix bytes for a page's fence pointer
    std::vector<uint8_t> get_prefix(size_t page_index) const {
        size_t offset = get_fence_pointer_offset(page_index);
        return std::vector<uint8_t>(
            fence_pointers_raw.begin() + offset,
            fence_pointers_raw.begin() + offset + prefix_length
        );
    }
    
    // Get diff_depth (3 bytes, big-endian) for a page's fence pointer
    uint32_t get_diff_depth(size_t page_index) const {
        size_t offset = get_fence_pointer_offset(page_index) + prefix_length;
        return (static_cast<uint32_t>(fence_pointers_raw[offset]) << 16) |
               (static_cast<uint32_t>(fence_pointers_raw[offset + 1]) << 8) |
               static_cast<uint32_t>(fence_pointers_raw[offset + 2]);
    }
    
    // Get differentiator (1 byte) for a page's fence pointer
    uint8_t get_differentiator(size_t page_index) const {
        size_t offset = get_fence_pointer_offset(page_index) + prefix_length + 3;
        return fence_pointers_raw[offset];
    }
    
    // Check if a page's fence pointer is invalid (sentinel: diff_depth == 0 && differentiator == 0xFF)
    // This is an illegal combination: valid pages have diff_depth > 0, or diff_depth == 0 with differentiator == 0
    bool is_invalid_fence_pointer(size_t page_index) const {
        // First check if page is valid - if it is, it's never invalid
        if (is_page_valid(page_index)) {
            return false;
        }
        
        // For invalid pages, check sentinel pattern: diff_depth == 0 && differentiator == 0xFF
        uint32_t diff_depth = get_diff_depth(page_index);
        uint8_t differentiator = get_differentiator(page_index);
        
        return (diff_depth == 0 && differentiator == 0xFF);
    }
    
    // Check if a page is valid
    bool is_page_valid(size_t page_index) const {
        if (page_index >= valid_pages_bitmap.size() * 8) {
            return false;
        }
        size_t byte_idx = page_index / 8;
        int bit = page_index % 8;
        return (valid_pages_bitmap[byte_idx] & (1 << bit)) != 0;
    }

    // Map a valid-page ordinal within a chunk back to its physical page.  The
    // restart fence format returns the same ordinal the legacy separator walk
    // reaches; selecting through the existing valid-page bitmap preserves
    // overflow-page skipping without adding an item-scaled resident index.
    size_t select_chunk_valid_page(const ChunkEntry& chunk,
                                   uint32_t ordinal) const {
        const uint64_t bitmap_pages =
            static_cast<uint64_t>(valid_pages_bitmap.size()) * 8;
        const uint64_t end = std::min(chunk.end_page_index, bitmap_pages);
        if (chunk.start_page_index >= end) return SIZE_MAX;

        uint64_t page = chunk.start_page_index;
        while (page < end) {
            const size_t byte_index = static_cast<size_t>(page / 8);
            const uint64_t byte_base = static_cast<uint64_t>(byte_index) * 8;
            const unsigned first_bit = static_cast<unsigned>(page - byte_base);
            const unsigned last_bit = static_cast<unsigned>(
                std::min<uint64_t>(end, byte_base + 8) - byte_base);
            const unsigned low_mask = 0xffu << first_bit;
            const unsigned high_mask =
                last_bit == 8 ? 0xffu : ((1u << last_bit) - 1u);
            unsigned bits = valid_pages_bitmap[byte_index] & low_mask & high_mask;
            const unsigned count = static_cast<unsigned>(__builtin_popcount(bits));
            if (ordinal < count) {
                while (ordinal-- != 0) bits &= bits - 1;
                return byte_base + static_cast<unsigned>(__builtin_ctz(bits));
            }
            ordinal -= count;
            page = byte_base + 8;
        }
        return SIZE_MAX;
    }
    
    // Seek through the existing bitmap, excluding unpublished chunk gaps.
    size_t next_valid_page(size_t at_or_after) const {
        const size_t limit = valid_pages_bitmap.size() * size_t{8};
        size_t page = at_or_after;
        while (page < limit) {
            const size_t byte = page / 8;
            const unsigned bits = valid_pages_bitmap[byte] & (0xffu << (page % 8));
            if (bits != 0) {
                page = byte * 8 + static_cast<unsigned>(__builtin_ctz(bits));
                if (chunks.empty() || chunk_for_page(page)) return page;
                ++page;
            } else page = (byte + 1) * 8;
        }
        return SIZE_MAX;
    }

    // Seek before an existing record-start page.
    size_t previous_valid_page(size_t before) const {
        size_t limit = std::min(before, valid_pages_bitmap.size() * size_t{8});
        while (limit != 0) {
            const size_t byte = (limit - 1) / 8;
            const unsigned count = static_cast<unsigned>((limit - 1) % 8 + 1);
            const unsigned bits = valid_pages_bitmap[byte] & ((1u << count) - 1u);
            if (bits != 0) {
                const size_t page = byte * 8 + (31u - static_cast<unsigned>(__builtin_clz(bits)));
                if (chunks.empty() || chunk_for_page(page)) return page;
                limit = page;
            } else limit = byte * 8;
        }
        return SIZE_MAX;
    }

    // Check if a page is an overflow-only page (continuation page)
    // Overflow pages are simply pages where valid_pages_bitmap bit is 0
    bool is_overflow_page(size_t page_index) const {
        return !is_page_valid(page_index);
    }
    
    // Find the base page for an overflow page by scanning backwards
    // Returns the page index of the base page, or the original page_index if it's already a base page
    size_t find_base_page(size_t page_index) const {
        // If it's already a base page (valid), return it
        if (is_page_valid(page_index)) {
            return page_index;
        }
        
        // Scan backwards to find the base page (first valid page)
        size_t current = page_index;
        while (current > 0) {
            size_t prev = current - 1;
            if (is_page_valid(prev)) {
                // Found a base page (valid page)
                return prev;
            }
            // Previous page is also overflow, continue scanning
            current = prev;
        }
        
        // If we reached the beginning without finding a base page, return the original
        // (shouldn't happen in practice, but handle gracefully)
        return page_index;
    }
    
    // Old stuff - likely to be deleted
    // // Get prefix length for a page (extracted from packed prefix_lengths)
    // uint8_t get_prefix_length_value(size_t page_index) const {
    //     // Each pair of bytes encodes 8 pages
    //     size_t pair_idx = page_index / 8;
    //     size_t page_in_pair = page_index % 8;
        
    //     if (pair_idx * 2 + 1 >= prefix_lengths.size()) {
    //         return 0;  // Default to 0 if out of bounds
    //     }
        
    //     uint8_t pl_v1 = prefix_lengths[pair_idx * 2];
    //     uint8_t pl_v2 = prefix_lengths[pair_idx * 2 + 1];
        
    //     uint8_t pl_value;
    //     if (page_in_pair < 4) {
    //         // Extract from pl_v1 (pages 0-3)
    //         int shift = (page_in_pair % 4) * 2;
    //         pl_value = (pl_v1 >> shift) & 0x03;
    //     } else {
    //         // Extract from pl_v2 (pages 4-7)
    //         int shift = (page_in_pair % 4) * 2;
    //         pl_value = (pl_v2 >> shift) & 0x03;
    //     }
        
    //     return pl_value;
    // }
    
    // Get SSTable file path for a page
    // Computes SSTable ID using arithmetic: all SSTables except last have 16384 pages
    std::string get_sstable_path(size_t page_index, const std::string& data_directory) const {
        if (sstable_ids.empty()) {
            return "";
        }
        
        // Compute which SSTable this page belongs to
        size_t sstable_index = page_index / PAGES_PER_SSTABLE;
        
        // Clamp to valid SSTable IDs
        if (sstable_index >= sstable_ids.size()) {
            sstable_index = sstable_ids.size() - 1;  // Use last SSTable
        }
        
        uint64_t sstable_id = sstable_ids[sstable_index];

        // snprintf on a stack buffer, not an ostringstream: this runs once per
        // PHYSICAL PAGE READ (~1.18/get), and the stream variant constructed a
        // locale-aware stream object plus a heap string on the hottest read
        // path (arch v2 phase 3).
        return SstablePath(data_directory, bucket_id, sstable_id, file_number);
    }
    
    // Get page offset within SSTable for a given page index
    size_t get_page_offset_in_sstable(size_t page_index) const {
        return page_index % PAGES_PER_SSTABLE;
    }
    
    // Comparator for linear search
    // Returns TRUE when key >= fence_pointer, FALSE when key < fence_pointer
    struct Comparator {
        const BucketMetadata& bucket;
        const std::vector<uint8_t>& search_key;
        
        // Returns true if key >= fence_pointer at page_index
        // Returns false if key < fence_pointer at page_index
        bool operator()(const std::vector<uint8_t>& key, size_t page_index) const {
            // TODO: Implement
            (void)key;
            (void)page_index;
            return false;
        }
    };
    
    // Check if a key matches the range for a page
    // Key belongs to page if: key >= this page's fence pointer AND (no next page OR key < next page's fence pointer)
    bool key_matches_page_range(const std::vector<uint8_t>& key, size_t page_index) const {
        if (is_invalid_fence_pointer(page_index) || !is_page_valid(page_index)) {
            return false;
        }
        
        // Use Comparator to check if key is in range
        Comparator comp{*this, key};
        
        // Check if key >= this page's fence pointer
        // comp(key, page_index) returns true if key < fence_pointer
        // So if true, key is NOT in this page
        bool key_lt_fence = comp(key, page_index);
        if (key_lt_fence) {
            std::cout << "      key < fence_pointer for page " << page_index << std::endl;
            return false;
        }
        
        // Check if key < next page's fence pointer
        size_t num_pages = fence_pointers_raw.size() / entry_size();
        if (page_index + 1 < num_pages) {
            // Find next valid page
            size_t next_page = page_index + 1;
            while (next_page < num_pages && !is_page_valid(next_page)) {
                next_page++;
            }
            if (next_page < num_pages && !is_invalid_fence_pointer(next_page)) {
                // comp(key, next_page) returns true if key < next_fence_pointer
                // If false, key >= next_fence_pointer, so key is NOT in this page
                bool key_lt_next_fence = comp(key, next_page);
                if (!key_lt_next_fence) {
                    std::cout << "      key >= next_fence_pointer (next_page=" << next_page << ") for page " << page_index << std::endl;
                    return false;
                }
            } else {
                std::cout << "      no valid next page after " << page_index << std::endl;
            }
        } else {
            std::cout << "      page " << page_index << " is last page" << std::endl;
        }
        
        std::cout << "      key matches range for page " << page_index << std::endl;
        return true;
    }
    
    // Helper function to compare key to a fence pointer (from ChunkEntry)
    // Returns: -1 if key < fence_pointer, 0 if key == fence_pointer, +1 if key > fence_pointer
    int compare_key_to_fence_pointer(const std::vector<uint8_t>& key,
                                      const uint8_t* prefix, uint32_t diff_depth,
                                      uint8_t differentiator, uint8_t fp_prefix_length) const {
        // Compare prefix bytes
        size_t prefix_len = std::min(static_cast<size_t>(fp_prefix_length), key.size());
        for (size_t i = 0; i < prefix_len; ++i) {
            if (key[i] < prefix[i]) return -1;
            if (key[i] > prefix[i]) return 1;
        }
        
        // If key is shorter than prefix length, key < fence_pointer
        if (key.size() < fp_prefix_length) {
            return -1;
        }
        
        // Prefixes match - compare at diff_depth
        if (diff_depth >= key.size()) {
            return -1;  // key < fence_pointer
        }
        
        uint8_t key_byte_at_depth = key[diff_depth];
        if (key_byte_at_depth < differentiator) return -1;
        if (key_byte_at_depth > differentiator) return 1;
        
        return 0;  // Equal at diff_depth
    }
    
    // Exact unsigned byte ordering, including short and binary separators.
    // Returns: -1 if key < separator, 0 if key == separator, +1 if key > separator
    int compare_key_to_separator(const std::vector<uint8_t>& key, const uint8_t* separator,
                                 size_t separator_len) const {
        return detail::CompareKeyBytes(key.data(), key.size(), separator, separator_len);
    }

    template <typename Allocator>
    int compare_key_to_separator(
        const std::vector<uint8_t>& key,
        const std::vector<uint8_t, Allocator>& separator) const {
        return compare_key_to_separator(key, separator.data(), separator.size());
    }
    
    // Helper function to decompress chunk data
    // Returns decompressed data, or empty vector on error
    // Decompress into a caller-provided buffer that keeps its capacity across
    // calls — the query hot path must not allocate per lookup (measured: the
    // allocating variants cost ~60% of all read-path CPU cycles).
    bool decompress_chunk_data_into(const ChunkEntry& chunk, std::vector<uint8_t>& out) const {
        if (RestartFenceEnabled())
            return DecodeRestartFence(chunk.compressed_data, &out);

        // ONE-ENTRY CHUNK CACHE + REUSED DCtx (arch v2 phase 3). Two facts make
        // this safe and cheap: chunk blobs are IMMUTABLE (a ChunkEntry's
        // compressed_data never changes after load, so its data pointer+size
        // identify its content for the metadata object's lifetime, and the
        // caller holds the metadata alive via shared_ptr for the whole probe),
        // and readers exhibit locality (consecutive candidates in the same run
        // hit the same chunk; re-decompressing identical bytes was pure waste).
        // The plain ZSTD_decompress also constructed a DCtx PER CALL; the
        // thread_local context removes that setup cost from every fence lookup.
        // Keyed by CONTENT, not pointer: a retired run's blob can be freed and
        // a new allocation land at the same address, and serving stale
        // separators there would misroute a fence lookup into a false miss.
        // The compressed blob is a few KB, so the hit-path memcmp is orders
        // cheaper than the decompress it replaces, and immune to reuse.
        struct TlZstd {
            ZSTD_DCtx* dctx = nullptr;
            std::vector<uint8_t> key_blob;
            std::vector<uint8_t> cached;
            ~TlZstd() { if (dctx) ZSTD_freeDCtx(dctx); }
        };
        static thread_local TlZstd tl;
        if (!tl.cached.empty() &&
            tl.key_blob.size() == chunk.compressed_data.size() &&
            std::memcmp(tl.key_blob.data(), chunk.compressed_data.data(),
                        tl.key_blob.size()) == 0) {
            ++Tally().chunk_hits;
            out = tl.cached;   // hit: one memcpy, no zstd work
            return true;
        }
        ++Tally().chunk_misses;
        unsigned long long decompressed_size = ZSTD_getFrameContentSize(
            chunk.compressed_data.data(), chunk.compressed_data.size());
        if (decompressed_size == ZSTD_CONTENTSIZE_ERROR || decompressed_size == ZSTD_CONTENTSIZE_UNKNOWN) {
            return false;
        }
        out.resize(decompressed_size);  // grows capacity once, then reuses
        if (!tl.dctx) tl.dctx = ZSTD_createDCtx();
        size_t result = tl.dctx
            ? ZSTD_decompressDCtx(tl.dctx, out.data(), decompressed_size,
                                  chunk.compressed_data.data(), chunk.compressed_data.size())
            : ZSTD_decompress(out.data(), decompressed_size,
                              chunk.compressed_data.data(), chunk.compressed_data.size());
        if (ZSTD_isError(result) || result != decompressed_size) return false;
        tl.key_blob.assign(chunk.compressed_data.begin(), chunk.compressed_data.end());
        tl.cached = out;
        return true;
    }

    std::vector<uint8_t> decompress_chunk_data(const ChunkEntry& chunk) const {
        if (RestartFenceEnabled()) {
            std::vector<uint8_t> decoded;
            if (!DecodeRestartFence(chunk.compressed_data, &decoded)) return {};
            return decoded;
        }

        // Get decompressed size
        unsigned long long decompressed_size = ZSTD_getFrameContentSize(
            chunk.compressed_data.data(), chunk.compressed_data.size()
        );
        
        if (decompressed_size == ZSTD_CONTENTSIZE_ERROR || decompressed_size == ZSTD_CONTENTSIZE_UNKNOWN) {
            return std::vector<uint8_t>();  // Error
        }
        
        // Allocate buffer for decompressed data
        std::vector<uint8_t> decompressed(decompressed_size);
        
        // Decompress
        size_t result = ZSTD_decompress(
            decompressed.data(), decompressed_size,
            chunk.compressed_data.data(), chunk.compressed_data.size()
        );
        
        if (ZSTD_isError(result) || result != decompressed_size) {
            return std::vector<uint8_t>();  // Error
        }
        
        return decompressed;
    }
    
    // Helper function to parse decompressed chunk data into separators
    // Format: [varint(length)][separator_bytes] repeated
    // Returns vector of separator byte vectors
    std::vector<std::vector<uint8_t>> parse_chunk_separators(const std::vector<uint8_t>& decompressed_data) const {
        std::vector<std::vector<uint8_t>> separators;
        size_t offset = 0;
        
        while (offset < decompressed_data.size()) {
            // Decode varint length
            auto [separator_length, varint_bytes] = DecodeVarint(
                decompressed_data.data() + offset, 
                decompressed_data.size() - offset
            );
            
            if (varint_bytes == 0 || offset + varint_bytes + separator_length > decompressed_data.size()) {
                break;  // Error or end of data
            }
            
            // Extract separator bytes
            std::vector<uint8_t> separator(
                decompressed_data.begin() + offset + varint_bytes,
                decompressed_data.begin() + offset + varint_bytes + separator_length
            );
            separators.push_back(std::move(separator));
            
            offset += varint_bytes + separator_length;
        }
        
        return separators;
    }
    
    // Check if key is within a chunk's range
    // TODO: Reimplement using new chunk-based format with chunk_separators and compressed data
    bool key_in_chunk_range(const std::vector<uint8_t>& key, const ChunkEntry& chunk) const {
        // STUBBED OUT - needs reimplementation for new format
        (void)key;
        (void)chunk;
        return false;
        
        /* OLD IMPLEMENTATION - commented out for new format
        // Check if key >= chunk.start_fence_pointer
        int cmp_start = compare_key_to_fence_pointer(key, chunk.start_prefix, chunk.start_diff_depth,
                                                      chunk.start_differentiator, chunk.start_prefix_length);
        if (cmp_start < 0) {
            return false;  // key < start_fence_pointer
        }
        
        // Check if key < chunk.end_fence_pointer (or sentinel)
        // Sentinel check: if end is all 0xFF, it's the last chunk
        bool is_sentinel = (chunk.end_prefix[0] == 0xFF && chunk.end_prefix[1] == 0xFF &&
                           chunk.end_prefix[2] == 0xFF && chunk.end_prefix[3] == 0xFF &&
                           chunk.end_diff_depth == 0xFFFFFF && chunk.end_differentiator == 0xFF);
        
        if (is_sentinel) {
            return true;  // Last chunk, key is in range
        }
        
        int cmp_end = compare_key_to_fence_pointer(key, chunk.end_prefix, chunk.end_diff_depth,
                                                   chunk.end_differentiator, chunk.end_prefix_length);
        return cmp_end < 0;  // key < end_fence_pointer
        */
    }
    
    // FENCE-RESOLUTION COUNTERS. Perf put ~23% of at-rest reader CPU in this one
    // operation (find_candidate_page 8.25% + zstd 10.3% + DecodeVarint 2.28% + memcmp
    // 2.33%), but that lumps three different costs whose fixes are unrelated:
    //   - chunk-cache MISS -> a real zstd decompress (HUF table build dominates a
    //     few-KB stream, and a reused DCtx cannot avoid it)
    //   - chunk-cache HIT  -> a compressed-blob memcmp plus a FULL COPY of the
    //     decompressed stream into the caller's scratch
    //   - the SEPARATOR WALK -> linear, varint-framed, averaging half the chunk
    // Optimising the wrong one is wasted work, so count them instead of guessing.
    // Relaxed adds on a per-Get path, so they are reported but should be read as
    // instrumented-build figures (see the 6.1% instrument overhead already measured).
    struct FenceCounters {
        std::atomic<uint64_t> calls{0};
        std::atomic<uint64_t> chunk_hits{0};
        std::atomic<uint64_t> chunk_misses{0};
        std::atomic<uint64_t> seps_walked{0};   // separators compared, summed
        std::atomic<uint64_t> linear_path{0};   // chunks.empty() fallback taken
        // GEOMETRY, to resolve a contradiction: TARGET_CHUNK_SIZE is 64 pages
        // (src/bucket_metadata.cpp:473) and the walk skips invalid pages BEFORE
        // counting, so <=64 comparisons per call should be the ceiling -- yet
        // seps/call measured 512.8. Either chunks are far larger than the target on
        // disk, or the walk is not bounded the way the code reads. These say which.
        std::atomic<uint64_t> span_total{0};    // (end_page_index - start_page_index) per call
        std::atomic<uint64_t> chunks_total{0};  // chunks.size() per call
        std::atomic<uint64_t> restart_calls{0};
        std::atomic<uint64_t> restart_decode_failures{0};
    };
    static FenceCounters& Fence() {
        static FenceCounters f;
        return f;
    }
    // The totals above are global cache lines. Every reader thread used to
    // RMW them four or five times per point lookup; at 1B relational the
    // instructions after those lock adds held 59% of this function's cycles
    // (~2% of all CPU, 2026-10-16 profile). Each thread now tallies privately
    // and publishes to the same totals every kFencePublishCalls calls and at
    // thread exit, so readers of Fence() lag by at most that many per thread.
    struct FenceTally {
        uint64_t calls = 0, chunk_hits = 0, chunk_misses = 0, seps_walked = 0,
                 linear_path = 0, span_total = 0, chunks_total = 0,
                 restart_calls = 0, restart_decode_failures = 0;
        void Publish() noexcept {
            FenceCounters& f = Fence();
            const auto add = [](std::atomic<uint64_t>& total, uint64_t& local) {
                if (local) total.fetch_add(local, std::memory_order_relaxed);
                local = 0;
            };
            add(f.calls, calls); add(f.chunk_hits, chunk_hits);
            add(f.chunk_misses, chunk_misses); add(f.seps_walked, seps_walked);
            add(f.linear_path, linear_path); add(f.span_total, span_total);
            add(f.chunks_total, chunks_total); add(f.restart_calls, restart_calls);
            add(f.restart_decode_failures, restart_decode_failures);
        }
        ~FenceTally() { Publish(); }
    };
    static constexpr uint64_t kFencePublishCalls = 256;
    static FenceTally& Tally() {
        static thread_local FenceTally tally;
        return tally;
    }

    // Find the single unique base page that might contain the given key
    // Returns the page index of the base page, or SIZE_MAX if not found
    size_t find_candidate_page(const std::vector<uint8_t>& key) const {
        FenceTally& tally = Tally();
        if (++tally.calls == kFencePublishCalls) tally.Publish();
        
        // If chunks haven't been built, fall back to linear search over all pages
        if (chunks.empty()) {
            ++tally.linear_path;
            size_t num_pages = fence_pointers_raw.size() / entry_size();
            if (num_pages == 0) return SIZE_MAX;
            
            Comparator comp{*this, key};
            size_t result = SIZE_MAX;
            
            // Linear search: find the rightmost base page where key >= fence_pointer
            for (size_t page_idx = 0; page_idx < num_pages; page_idx++) {
                if (!is_page_valid(page_idx)) {
                    // Overflow page - skip but don't update result
                    continue;
                }
                
                // Valid base page - check if key >= fence_pointer
                if (is_invalid_fence_pointer(page_idx)) {
                    // Invalid fence pointer - skip
                    continue;
                }
                
                // Check if key >= fence_pointer (comp returns TRUE)
                if (comp(key, page_idx)) {
                    // Key >= fence_pointer - update result to this base page
                    result = page_idx;
                } else {
                    // Key < fence_pointer - we've gone too far, break
                    break;
                }
            }
            
            return result;
        }
        
        // Binary search over inter-chunk separators to find which chunk contains the key
        // There are chunk_count - 1 inter-chunk separators
        // Being to the left of separator N means key is in chunk N
        // Being to the right means key is in chunk N+1
        size_t chunk_index = SIZE_MAX;
        
        if (chunks.empty()) {
            return SIZE_MAX;
        }
        
        // If there are no inter-chunk separators, there's only one chunk
        if (chunk_separators.empty()) {
            chunk_index = 0;
        } else {
            // Binary search over inter-chunk separators
            size_t low = 0;
            size_t high = chunk_separators.size();
            
            while (low < high) {
                size_t mid = low + (high - low) / 2;
                int cmp = compare_key_to_separator(key, chunk_separators[mid]);
                
                if (cmp < 0) {
                    // key < separator[mid], so key is in chunk mid
                    high = mid;
                } else {
                    // key >= separator[mid], so key is in chunk mid+1 or later
                    low = mid + 1;
                }
            }
            
            // 'low' is the chunk index (0-indexed)
            chunk_index = low;
        }
        
        // Validate chunk_index
        if (chunk_index >= chunks.size()) {
            return SIZE_MAX;
        }
        
        const ChunkEntry& chunk = chunks[chunk_index];
        tally.span_total += chunk.end_page_index - chunk.start_page_index;
        tally.chunks_total += chunks.size();

        if (RestartFenceEnabled()) {
            uint64_t local_seps = 0;
            const std::optional<uint32_t> ordinal =
                FindRestartFencePageOrdinal(chunk.compressed_data, key,
                                            &local_seps);
            ++tally.restart_calls;
            if (local_seps != 0)
                tally.seps_walked += local_seps;
            if (!ordinal || *ordinal > chunk.num_separators) {
                ++tally.restart_decode_failures;
                return SIZE_MAX;
            }
            const size_t page = select_chunk_valid_page(chunk, *ordinal);
            if (page == SIZE_MAX) {
                ++tally.restart_decode_failures;
            }
            return page;
        }

        // Decompress into a per-thread scratch buffer (capacity reused across
        // queries) and walk the varint-framed separator stream IN PLACE. The
        // previous implementation materialized every separator as its own
        // heap vector per query — ~60% of all read-path CPU cycles.
        static thread_local std::vector<uint8_t> scratch;
        if (!decompress_chunk_data_into(chunk, scratch)) {
            return SIZE_MAX;  // Decompression failed
        }
        // An EMPTY stream is valid: a single-valid-page chunk has zero
        // separators; the walk below then yields its first valid page.
        const uint8_t* sep_data = scratch.data();
        const size_t sep_stream_len = scratch.size();
        size_t sep_off = 0;  // sequential cursor: separators are consumed in page order

        // Each separator corresponds to a valid page within the chunk, in order.
        // Separator N is the first key of valid page N+1 (page 0 has no separator):
        //   Page N contains keys < separator[N] and >= separator[N-1].
        size_t result = SIZE_MAX;
        // Counting separators with an atomic INSIDE this loop cost ~512 shared-cache-line
        // RMWs per Get across 8 threads and inflated the very t_nondev it was measuring
        // from 13.5us to 21us. Accumulate locally, publish once at the end.
        uint64_t local_seps = 0;
        struct SepFlush {
            uint64_t& n;
            ~SepFlush() { Tally().seps_walked += n; }
        } sep_flush{local_seps};
        for (size_t page_idx = chunk.start_page_index;
             page_idx < chunk.end_page_index;
             ++page_idx) {

            // Only process valid pages (separators only exist for valid pages)
            if (!is_page_valid(page_idx)) {
                continue;
            }

            if (sep_off >= sep_stream_len) {
                // No more separators — the last valid page is a candidate
                result = page_idx;
                continue;
            }

            auto [sep_len, varint_bytes] = DecodeVarint(sep_data + sep_off, sep_stream_len - sep_off);
            if (varint_bytes == 0 || sep_off + varint_bytes + sep_len > sep_stream_len) {
                // Malformed/exhausted stream: treat like no-more-separators
                result = page_idx;
                continue;
            }

            // Compare key to the separator (first key of the NEXT valid page)
            ++local_seps;   // accumulated locally; ONE atomic per call, not per separator
            int cmp = compare_key_to_separator(key, sep_data + sep_off + varint_bytes, sep_len);
            if (cmp < 0) {
                // key < separator: key belongs to this page
                result = page_idx;
                break;
            }

            // key >= separator: advance to the next separator/page
            sep_off += varint_bytes + sep_len;
        }

        return result;
        
        // STUBBED OUT - needs reimplementation for new format
        // Check chunk at 'low'
        /* OLD IMPLEMENTATION - commented out for new format
        if (low < chunks.size()) {
            size_t candidate = search_in_chunk(chunks[low]);
            if (candidate != SIZE_MAX) {
                return candidate;
            }
        }
        */
        
        // For now, return SIZE_MAX (not found) since implementation is stubbed
        return SIZE_MAX;
        
        /* OLD IMPLEMENTATION - commented out for new format
        // Check previous chunk at 'low - 1' (for boundary cases)
        if (low > 0) {
            size_t candidate = search_in_chunk(chunks[low - 1]);
            if (candidate != SIZE_MAX) {
                return candidate;
            }
        }
        
        // Key not found in any chunk
        return SIZE_MAX;
        */
    }
    
    // Load metadata from disk files
    // Returns error code on failure
    std::error_code load_from_disk(const std::string& data_directory, const std::string& bucket_id);

    // Persist one self-contained, checksummed metadata image.  Unlike the
    // legacy bmeta/vpmeta/csmeta triplet this has a single atomic rename commit
    // point, which is required before a compaction may retire source SSTs.
    std::error_code save_runmeta_atomic(const std::string& data_directory) const;
    // Commit the authoritative image durably before pruning its superseded
    // fragments. A crash may retain any subset of those obsolete names;
    // load_from_disk must still use the complete .rmeta, never the fragments.
    // Unlike generic fragment removal, cleanup here needs no second barrier.
    std::error_code finalize_runmeta_atomic(
        const std::string& data_directory) const;
    std::optional<uint64_t> runmeta_encoded_bytes() const;

    // Progressive compaction persists each partition-local metadata image
    // independently.  The tiny manifest is the commit point naming the exact
    // set of durable fragments; load_from_disk reconstructs the ordinary flat
    // BucketMetadata image in partition order.  A terminal .rmeta supersedes
    // the manifest and fragments.
    std::error_code save_runmeta_fragment_atomic(
        const std::string& data_directory,
        uint32_t fragment_ordinal) const;
    static std::error_code save_runmeta_manifest_atomic(
        const std::string& data_directory,
        const std::string& bucket_id,
        const std::vector<uint32_t>& fragment_ordinals);
    static std::error_code remove_runmeta_fragments(
        const std::string& data_directory,
        const std::string& bucket_id);
    // Only after durable invalidation, or after a terminal rmeta supersedes
    // every fragment. Keep the terminal image when supplied. Readers retain
    // their owned in-memory index; no read path opens the retired sidecar.
    static std::error_code remove_range_sidecars(
        const std::string& data_directory,
        const std::string& bucket_id, const RangeTombstoneImage::Ptr& keep = {});

    // Return the live suffix after removing `sstable_count` complete leading
    // SSTs.  The cut is accepted only when no retained fence chunk begins in
    // the removed address range; callers choose a chunk-safe frontier.
    std::optional<BucketMetadata> trim_sstable_prefix(size_t sstable_count) const;
    
    // Build chunks from page metadata
    // OLD VERSION - COMMENTED OUT - No longer needed with new chunk-based format
    // Creates variable-sized chunks that respect key-value boundaries
    // Ensures overflow pages stay with their base page in the same chunk
    // Returns error code on failure
    // std::error_code build_chunks();
    
    // Exclusive page limit at which a NEW entry may begin according to the
    // published fence chunks. Continuation reads may extend beyond this limit;
    // see ChunkEntry::readable_end_page_index and num_pages().
    size_t fence_pages() const {
        if (cached_num_pages_ != 0)
            return static_cast<size_t>(cached_fence_pages_);
        return scan_fence_pages();
    }

private:
    // Only mutable builders and the publication boundary walk the chunks.
    // Never consult a copied cache while deriving a replacement image.
    size_t scan_fence_pages() const {
        // In the new chunk-based format, calculate from chunks.
        if (chunks.empty()) {
            // Fallback to old format if no chunks
            if (entry_size() == 0) return 0;
            return fence_pointers_raw.size() / entry_size();
        }
        
        // Find the maximum end_page_index across all chunks
        size_t max_page = 0;
        for (const auto& chunk : chunks) {
            if (chunk.end_page_index > max_page) {
                max_page = chunk.end_page_index;
            }
        }
        return max_page;
    }

public:
    const ChunkEntry* chunk_for_page(size_t page_index) const {
        if (chunks.empty()) return nullptr;
        auto it = std::upper_bound(
            chunks.begin(), chunks.end(), page_index,
            [](size_t page, const ChunkEntry& chunk) {
                return page < chunk.start_page_index;
            });
        if (it == chunks.begin()) return nullptr;
        --it;
        return page_index >= it->start_page_index &&
                       page_index < it->end_page_index
            ? &*it : nullptr;
    }

    size_t fence_page_limit(size_t candidate_page) const {
        const ChunkEntry* chunk = chunk_for_page(candidate_page);
        return chunk == nullptr ? fence_pages()
                                : static_cast<size_t>(chunk->end_page_index);
    }

    size_t readable_page_limit(size_t candidate_page) const {
        const ChunkEntry* chunk = chunk_for_page(candidate_page);
        if (chunk == nullptr || chunk->readable_end_page_index == 0)
            return num_pages();
        return static_cast<size_t>(std::max(
            chunk->end_page_index, chunk->readable_end_page_index));
    }

private:
    size_t scan_num_pages() const {
        size_t max_page = scan_fence_pages();
        for (const ChunkEntry& chunk : chunks) {
            max_page = std::max<size_t>(
                max_page, static_cast<size_t>(chunk.readable_end_page_index));
        }
        return max_page;
    }

public:
    // Recompute BOTH limits even when a copied metadata image already carries
    // cached values: progressive seals and prefix trimming mutate chunks before
    // republishing the copy. Readers must not walk the whole run for a maximum
    // on each short scan, nor treat continuation-only pages as entry pages.
    void CacheNumPagesForPublication() {
        cached_fence_pages_ = static_cast<uint64_t>(scan_fence_pages());
        uint64_t readable = cached_fence_pages_;
        cached_data_pages_ = chunks.empty() ? readable : 0;
        uint64_t covered_end = 0;
        for (const ChunkEntry& chunk : chunks) {
            readable = std::max(readable, chunk.readable_end_page_index);
            const uint64_t end = std::max(chunk.end_page_index, chunk.readable_end_page_index);
            const uint64_t begin = std::max(covered_end, chunk.start_page_index);
            if (end > begin) cached_data_pages_ += end - begin;
            covered_end = std::max(covered_end, end);
        }
        cached_num_pages_ = readable;
    }

    // Published payload page estimate, excluding ordinal holes between short
    // SSTs and counting overlapping continuation extents once. A scheduler
    // reads this scalar; it must not rewalk every fence or stat every SST on
    // each poll. This estimates payload I/O, not metadata/padding writes.
    uint64_t data_pages() const { return cached_data_pages_; }

    // Exclusive physical page limit readable by an entry that began before
    // fence_pages(). Complete/legacy images have no separate continuation
    // extent, so their fence limit remains authoritative. Published metadata
    // takes the O(1) branch; mutable builder/test objects retain the exact scan.
    size_t num_pages() const {
        if (cached_num_pages_ != 0)
            return static_cast<size_t>(cached_num_pages_);
        return scan_num_pages();
    }
    
    // Utility function to dump chunk separator data for a given chunk
    // Returns a vector of separator byte vectors
    std::vector<std::vector<uint8_t>> dump_chunk_separators(size_t chunk_index) const {
        std::vector<std::vector<uint8_t>> result;
        
        if (chunk_index >= chunks.size()) {
            return result;  // Invalid chunk index
        }
        
        const ChunkEntry& chunk = chunks[chunk_index];
        
        // Decompress chunk data
        std::vector<uint8_t> decompressed = decompress_chunk_data(chunk);
        if (decompressed.empty()) {
            return result;  // Decompression failed
        }
        
        // Parse and return separators
        return parse_chunk_separators(decompressed);
    }
    
    // Utility function to print chunk separator data in hex format
    void print_chunk_separators(size_t chunk_index, std::ostream& os = std::cout) const {
        if (chunk_index >= chunks.size()) {
            os << "Invalid chunk index: " << chunk_index << " (max: " << (chunks.size() - 1) << ")" << std::endl;
            return;
        }
        
        const ChunkEntry& chunk = chunks[chunk_index];
        os << "Chunk " << chunk_index << ":" << std::endl;
        os << "  Page range: [" << chunk.start_page_index << ", " << chunk.end_page_index << ")" << std::endl;
        os << "  Number of separators: " << chunk.num_separators << std::endl;
        os << "  Compressed size: " << chunk.compressed_data.size() << " bytes" << std::endl;
        
        // Decompress and parse separators
        std::vector<uint8_t> decompressed = decompress_chunk_data(chunk);
        if (decompressed.empty()) {
            os << "  ERROR: Failed to decompress chunk data" << std::endl;
            return;
        }
        
        os << "  Uncompressed size: " << decompressed.size() << " bytes" << std::endl;
        
        std::vector<std::vector<uint8_t>> separators = parse_chunk_separators(decompressed);
        os << "  Parsed separators: " << separators.size() << std::endl;
        os << std::endl;
        
        // Print each separator
        for (size_t i = 0; i < separators.size(); ++i) {
            os << "  Separator " << i << " (page " << (chunk.start_page_index + i) << "): ";
            os << std::hex << std::setfill('0');
            for (size_t j = 0; j < separators[i].size(); ++j) {
                os << std::setw(2) << static_cast<unsigned int>(separators[i][j]);
            }
            os << std::dec << std::endl;
        }
    }
};

} // namespace axiom

#endif // BUCKET_METADATA_H
