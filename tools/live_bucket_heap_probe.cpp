#include "bucket_metadata.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <malloc.h>
#include <memory>
#include <shared_mutex>
#include <string>
#include <time.h>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

struct AllocationTotals {
    uint64_t logical_bytes = 0;
    uint64_t requested_bytes = 0;
    uint64_t usable_bytes = 0;
    uint64_t chunk_bytes = 0;
    uint64_t allocations = 0;
    uint64_t mmap_allocations = 0;
};

struct ProbeTotals {
    AllocationTotals metadata_objects;
    AllocationTotals bucket_ids;
    AllocationTotals fence_pointers;
    AllocationTotals valid_bitmaps;
    AllocationTotals sstable_ids;
    AllocationTotals chunk_entries;
    AllocationTotals compressed_chunks;
    AllocationTotals separator_vectors;
    AllocationTotals separator_bytes;
    AllocationTotals published_ranges;
    AllocationTotals published_range_keys;
    uint64_t buckets = 0;
    uint64_t chunks = 0;
    uint64_t separators = 0;
    uint64_t ranges = 0;
};

// Abseil's raw-hash CommonFields are the complete 32-byte flat_hash_map
// object for this empty hash/equality/allocator configuration.  slots_ is a
// type-erased pointer; each occupied map slot is the 24-byte value below.
// Keeping this debugger-only probe independent of Abseil's non-PIC support
// library lets it be dlopen'd into the already-running benchmark.
struct RawMetadataMap {
    const int8_t* control = nullptr;
    const void* slots = nullptr;
    size_t capacity = 0;
    size_t size = 0;
};

struct RawMetadataSlot {
    uint16_t bucket = 0;
    uint8_t padding[6]{};
    std::shared_ptr<const axiom::BucketMetadata> metadata;
};

static_assert(sizeof(RawMetadataMap) == 32);
static_assert(sizeof(RawMetadataSlot) == 24);

void RecordAllocation(AllocationTotals* totals, const void* pointer,
                      uint64_t logical_bytes, uint64_t requested_bytes) {
    totals->logical_bytes += logical_bytes;
    totals->requested_bytes += requested_bytes;
    if (pointer == nullptr || requested_bytes == 0) return;

    const auto* size_word = reinterpret_cast<const size_t*>(pointer) - 1;
    const size_t raw_size = *size_word;
    const size_t chunk_size = raw_size & ~static_cast<size_t>(0x7);
    const bool mmapped = (raw_size & static_cast<size_t>(0x2)) != 0;
    const size_t usable = malloc_usable_size(const_cast<void*>(pointer));

    totals->usable_bytes += usable;
    totals->chunk_bytes += chunk_size;
    ++totals->allocations;
    totals->mmap_allocations += mmapped ? 1 : 0;
}

template <typename T>
void RecordVector(AllocationTotals* totals, const std::vector<T>& values) {
    RecordAllocation(totals, values.data(), values.size() * sizeof(T),
                     values.capacity() * sizeof(T));
}

void RecordString(AllocationTotals* totals, const std::string& value) {
    const auto begin = reinterpret_cast<uintptr_t>(&value);
    const auto end = begin + sizeof(value);
    const auto data = reinterpret_cast<uintptr_t>(value.data());
    const bool uses_inline_storage = data >= begin && data < end;
    totals->logical_bytes += value.size() + 1;
    if (uses_inline_storage) return;
    RecordAllocation(totals, value.data(), 0, value.capacity() + 1);
}

template <typename T>
const void* SharedControlBlock(const std::shared_ptr<T>& value) {
    static_assert(sizeof(value) == 2 * sizeof(void*));
    const void* words[2]{};
    std::memcpy(words, &value, sizeof(words));
    return words[1];
}

void RecordMetadata(const std::shared_ptr<const axiom::BucketMetadata>& owner,
                    ProbeTotals* totals) {
    if (!owner) return;
    const axiom::BucketMetadata& metadata = *owner;
    ++totals->buckets;

    // make_shared places the control block and object in one allocation.  The
    // second libstdc++ shared_ptr word points at that allocation's control
    // block, which is also the malloc return address.
    RecordAllocation(&totals->metadata_objects, SharedControlBlock(owner),
                     sizeof(metadata), sizeof(metadata));
    RecordString(&totals->bucket_ids, metadata.bucket_id);
    RecordVector(&totals->fence_pointers, metadata.fence_pointers_raw);
    RecordVector(&totals->valid_bitmaps, metadata.valid_pages_bitmap);
    RecordVector(&totals->sstable_ids, metadata.sstable_ids);

    RecordVector(&totals->chunk_entries, metadata.chunks);
    totals->chunks += metadata.chunks.size();
    for (const auto& chunk : metadata.chunks) {
        RecordVector(&totals->compressed_chunks, chunk.compressed_data);
    }

    RecordVector(&totals->separator_vectors, metadata.chunk_separators);
    totals->separators += metadata.chunk_separators.size();
    for (const auto& separator : metadata.chunk_separators) {
        RecordVector(&totals->separator_bytes, separator);
    }

    RecordVector(&totals->published_ranges, metadata.published_key_ranges);
    totals->ranges += metadata.published_key_ranges.size();
    for (const auto& range : metadata.published_key_ranges) {
        RecordVector(&totals->published_range_keys, range.first);
        RecordVector(&totals->published_range_keys, range.second);
    }
}

void Add(AllocationTotals* into, const AllocationTotals& from) {
    into->logical_bytes += from.logical_bytes;
    into->requested_bytes += from.requested_bytes;
    into->usable_bytes += from.usable_bytes;
    into->chunk_bytes += from.chunk_bytes;
    into->allocations += from.allocations;
    into->mmap_allocations += from.mmap_allocations;
}

void WriteCategory(int fd, const char* name, const AllocationTotals& totals) {
    dprintf(fd,
            "%s\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\n",
            name,
            static_cast<unsigned long long>(totals.logical_bytes),
            static_cast<unsigned long long>(totals.requested_bytes),
            static_cast<unsigned long long>(totals.usable_bytes),
            static_cast<unsigned long long>(totals.chunk_bytes),
            static_cast<unsigned long long>(totals.usable_bytes >=
                                                    totals.requested_bytes
                                                ? totals.usable_bytes -
                                                      totals.requested_bytes
                                                : 0),
            static_cast<unsigned long long>(totals.chunk_bytes >=
                                                    totals.usable_bytes
                                                ? totals.chunk_bytes -
                                                      totals.usable_bytes
                                                : 0),
            static_cast<unsigned long long>(totals.allocations),
            static_cast<unsigned long long>(totals.mmap_allocations));
}

}  // namespace

// Diagnostic entry point intended for debugger injection into a stopped YCSB
// process.  map_address must point at Database::bucket_metadata_.  The probe
// performs no mutation and does not acquire the map mutex because the debugger
// has stopped every target thread while this function executes.
extern "C" __attribute__((visibility("default"))) int
axiom_probe_bucket_heap(const void* map_address, std::shared_mutex* map_mutex,
                        const char* output_path) {
    if (map_address == nullptr || map_mutex == nullptr ||
        output_path == nullptr) return -1;

    const std::shared_lock<std::shared_mutex> lock(*map_mutex);
    const auto* metadata_map = static_cast<const RawMetadataMap*>(map_address);
    const auto* slots = static_cast<const RawMetadataSlot*>(metadata_map->slots);
    ProbeTotals totals;
    uint64_t occupied = 0;
    for (size_t index = 0; index < metadata_map->capacity; ++index) {
        if (metadata_map->control[index] < 0) continue;
        ++occupied;
        RecordMetadata(slots[index].metadata, &totals);
    }
    const struct mallinfo2 malloc = mallinfo2();
    struct timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);

    const int fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                        0644);
    if (fd < 0) return -2;

    dprintf(fd,
            "category\tlogical_bytes\trequested_bytes\tusable_bytes\t"
            "chunk_bytes\tcapacity_padding_bytes\tallocator_header_bytes\t"
            "allocations\tmmap_allocations\n");
    AllocationTotals all;
#define AXIOM_WRITE_TOTAL(member, label) \
    WriteCategory(fd, label, totals.member); \
    Add(&all, totals.member)
    AXIOM_WRITE_TOTAL(metadata_objects, "metadata_objects");
    AXIOM_WRITE_TOTAL(bucket_ids, "bucket_ids");
    AXIOM_WRITE_TOTAL(fence_pointers, "fence_pointers");
    AXIOM_WRITE_TOTAL(valid_bitmaps, "valid_bitmaps");
    AXIOM_WRITE_TOTAL(sstable_ids, "sstable_ids");
    AXIOM_WRITE_TOTAL(chunk_entries, "chunk_entries");
    AXIOM_WRITE_TOTAL(compressed_chunks, "compressed_chunks");
    AXIOM_WRITE_TOTAL(separator_vectors, "separator_vectors");
    AXIOM_WRITE_TOTAL(separator_bytes, "separator_bytes");
    AXIOM_WRITE_TOTAL(published_ranges, "published_ranges");
    AXIOM_WRITE_TOTAL(published_range_keys, "published_range_keys");
#undef AXIOM_WRITE_TOTAL
    WriteCategory(fd, "total", all);
    dprintf(fd, "objects\tbuckets=%llu\tchunks=%llu\tseparators=%llu\tranges=%llu\n",
            static_cast<unsigned long long>(totals.buckets),
            static_cast<unsigned long long>(totals.chunks),
            static_cast<unsigned long long>(totals.separators),
            static_cast<unsigned long long>(totals.ranges));
    dprintf(fd, "map\treported_size=%llu\toccupied_controls=%llu\tcapacity=%llu\n",
            static_cast<unsigned long long>(metadata_map->size),
            static_cast<unsigned long long>(occupied),
            static_cast<unsigned long long>(metadata_map->capacity));
    dprintf(fd,
            "snapshot\tunix_ns=%llu\tmalloc_arena=%llu\tmalloc_inuse=%llu\t"
            "malloc_free=%llu\tmalloc_mmap=%llu\tmalloc_mmap_count=%llu\n",
            static_cast<unsigned long long>(now.tv_sec) * 1000000000ULL +
                static_cast<unsigned long long>(now.tv_nsec),
            static_cast<unsigned long long>(malloc.arena),
            static_cast<unsigned long long>(malloc.uordblks),
            static_cast<unsigned long long>(malloc.fordblks),
            static_cast<unsigned long long>(malloc.hblkhd),
            static_cast<unsigned long long>(malloc.hblks));
    close(fd);
    return 0;
}
