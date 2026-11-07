#include "bucket_metadata.h"
#include "record_page.h"
#include "storage_io.h"
#include "heap_accounting.h"
#include "phase_trace.h"
#include "io_retry.h"

#include <malloc.h>
#include <cstdlib>
#include "varint.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <system_error>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <sys/stat.h>

namespace axiom {

namespace {

struct BucketMetadataHeapCounters {
    std::mutex mutex;
    BucketMetadataHeapStats stats;
};

BucketMetadataHeapCounters& MetadataHeapCounters() {
    static BucketMetadataHeapCounters counters;
    return counters;
}

}  // namespace

void RecordBucketMetadataAllocation(void* pointer,
                                    uint64_t requested_bytes,
                                    BucketMetadataAllocationKind kind) noexcept {
    if (pointer == nullptr) return;
    const auto footprint = GetHeapAllocationFootprint(pointer);
    auto& counters = MetadataHeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    auto& stats = counters.stats;
    stats.current_requested_bytes += requested_bytes;
    stats.current_usable_bytes += footprint.usable;
    stats.current_chunk_bytes += footprint.chunk;
    ++stats.current_allocations;
    ++stats.allocation_calls;
    stats.peak_requested_bytes = std::max(
        stats.peak_requested_bytes, stats.current_requested_bytes);
    stats.peak_usable_bytes = std::max(
        stats.peak_usable_bytes, stats.current_usable_bytes);
    stats.peak_chunk_bytes = std::max(
        stats.peak_chunk_bytes, stats.current_chunk_bytes);
    stats.peak_allocations = std::max(
        stats.peak_allocations, stats.current_allocations);
    if (kind == BucketMetadataAllocationKind::kFenceImage) {
        stats.current_fence_image_requested_bytes += requested_bytes;
        stats.current_fence_image_usable_bytes += footprint.usable;
        stats.current_fence_image_chunk_bytes += footprint.chunk;
        ++stats.current_fence_images;
        ++stats.fence_image_allocation_calls;
        stats.peak_fence_image_requested_bytes = std::max(
            stats.peak_fence_image_requested_bytes,
            stats.current_fence_image_requested_bytes);
        stats.peak_fence_image_usable_bytes = std::max(
            stats.peak_fence_image_usable_bytes,
            stats.current_fence_image_usable_bytes);
        stats.peak_fence_image_chunk_bytes = std::max(
            stats.peak_fence_image_chunk_bytes,
            stats.current_fence_image_chunk_bytes);
        stats.peak_fence_images = std::max(
            stats.peak_fence_images, stats.current_fence_images);
    } else if (kind != BucketMetadataAllocationKind::kGeneral) {
        std::abort();
    }
}

void RecordBucketMetadataDeallocation(void* pointer,
                                      uint64_t requested_bytes,
                                      BucketMetadataAllocationKind kind) noexcept {
    if (pointer == nullptr) return;
    const auto footprint = GetHeapAllocationFootprint(pointer);
    auto& counters = MetadataHeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    auto& stats = counters.stats;
    if (stats.current_requested_bytes < requested_bytes ||
        stats.current_usable_bytes < footprint.usable ||
        stats.current_chunk_bytes < footprint.chunk ||
        stats.current_allocations == 0) {
        std::abort();
    }
    stats.current_requested_bytes -= requested_bytes;
    stats.current_usable_bytes -= footprint.usable;
    stats.current_chunk_bytes -= footprint.chunk;
    --stats.current_allocations;
    ++stats.deallocation_calls;
    if (kind == BucketMetadataAllocationKind::kFenceImage) {
        if (stats.current_fence_image_requested_bytes < requested_bytes ||
            stats.current_fence_image_usable_bytes < footprint.usable ||
            stats.current_fence_image_chunk_bytes < footprint.chunk ||
            stats.current_fence_images == 0) {
            std::abort();
        }
        stats.current_fence_image_requested_bytes -= requested_bytes;
        stats.current_fence_image_usable_bytes -= footprint.usable;
        stats.current_fence_image_chunk_bytes -= footprint.chunk;
        --stats.current_fence_images;
        ++stats.fence_image_deallocation_calls;
    } else if (kind != BucketMetadataAllocationKind::kGeneral) {
        std::abort();
    }
}

BucketMetadataHeapStats GetBucketMetadataHeapStats() noexcept {
    auto& counters = MetadataHeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    auto result = counters.stats;
    result.glibc_chunk_bytes_available = GlibcChunkAccountingAvailable();
    return result;
}

namespace {

constexpr char kRunMetaMagic[8] = {'A', 'X', 'R', 'M', 'E', 'T', 'A', '1'};
constexpr uint32_t kRunMetaVersion = 8;
constexpr char kRunMetaManifestMagic[8] = {
    'A', 'X', 'R', 'M', 'A', 'N', 'F', '1'};
constexpr uint32_t kRunMetaManifestVersion = 1;
constexpr uint32_t kMaxRunMetaFragments = 1U << 20;
constexpr uint64_t kMaxRunMetaBytes = 4ULL * 1024 * 1024 * 1024;
constexpr size_t kRunMetaWriteBufferBytes = 1ULL * 1024 * 1024;
constexpr uint64_t kRunMetaChecksumSeed = 1469598103934665603ULL;
using RunMetadataIoBytes = TrackedHeapVector<
    uint8_t, TrackedHeapTag::kRunMetadataIo>;

uint64_t ExtendRunMetaChecksum(uint64_t h, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t RunMetaChecksum(const uint8_t* p, size_t n) {
    return ExtendRunMetaChecksum(kRunMetaChecksumSeed, p, n);
}

template <typename T>
bool ConsumeScalar(const std::vector<uint8_t>& in, size_t& off, T* value) {
    static_assert(std::is_integral_v<T>);
    if (off > in.size() || in.size() - off < sizeof(T)) return false;
    std::memcpy(value, in.data() + off, sizeof(T));
    off += sizeof(T);
    return true;
}

template <typename T>
void AppendScalar(std::vector<uint8_t>* out, T value) {
    static_assert(std::is_integral_v<T>);
    const size_t offset = out->size();
    out->resize(offset + sizeof(T));
    std::memcpy(out->data() + offset, &value, sizeof(T));
}

bool WriteAll(int fd, const uint8_t* p, size_t n) {
    while (n != 0) {
        const ssize_t wrote = axiom::storage::write(fd, p, n);
        if (wrote > 0) {
            p += static_cast<size_t>(wrote);
            n -= static_cast<size_t>(wrote);
            continue;
        }
        if (wrote < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

std::string RunMetaPath(const std::string& data_directory,
                        const std::string& bucket_id) {
    return data_directory + "/" + bucket_id + ".rmeta";
}

std::string RunMetaManifestPath(const std::string& data_directory,
                                const std::string& bucket_id) {
    return data_directory + "/" + bucket_id + ".rmanifest";
}

std::string RunMetaFragmentPath(const std::string& data_directory,
                                const std::string& bucket_id,
                                uint32_t fragment_ordinal) {
    return data_directory + "/" + bucket_id + ".rfrag-" +
           std::to_string(fragment_ordinal);
}

std::string RangeSidecarPath(const std::string& data_directory,
                             const std::string& bucket_id, uint64_t checksum) {
    std::ostringstream name;
    name << data_directory << '/' << bucket_id << ".rdel-" << std::hex
         << std::setfill('0') << std::setw(16) << checksum;
    return name.str();
}

template <class Bytes>
std::error_code ReadBoundedFile(const std::string& path,
                                uint64_t max_bytes, Bytes* out);

std::error_code RangeStatusError(const Status& status) {
    if (status.ok()) return {};
    if (status.IsBusy()) return std::make_error_code(std::errc::not_enough_memory);
    if (status.IsInvalidArgument()) return std::make_error_code(std::errc::invalid_argument);
    return std::make_error_code(std::errc::illegal_byte_sequence);
}

std::error_code SyncDirectory(const std::string& data_directory) {
    PhaseTrace trace(data_directory);
    const int fd = axiom::storage::open(data_directory.c_str(),
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return std::error_code(errno, std::system_category());
    int synced;
    do { synced = axiom::storage::fsync(fd); } while (synced != 0 && errno == EINTR);
    if (synced != 0) {
        const int e = errno ? errno : EIO;
        axiom::storage::close(fd);
        // This barrier covers prerequisite SST names as well as metadata.
        // Rewriting a retained metadata image does not restore lost SST
        // namespace/inode writeback, so an owned DB must stop publication.
        if (current_io_retry_context) FailIoDurability(e, "metadata-directory-sync");
        return std::error_code(e, std::system_category());
    }
    if (axiom::storage::close(fd) != 0)
        return std::error_code(errno, std::system_category());
    trace.Mark("metadata-directory-sync");
    return {};
}

std::error_code RemoveRunMetaFragments(
    const std::string& data_directory,
    const std::string& bucket_id,
    bool sync_removals) {
    bool removed_any = false;
    std::error_code ec;
    const bool removed_manifest = axiom::storage::fs::remove(
        RunMetaManifestPath(data_directory, bucket_id), ec);
    if (ec) return ec;
    removed_any = removed_manifest;
    const std::string fragment_prefix = bucket_id + ".rfrag-";
    for (const auto& entry :
         axiom::storage::fs::directory_iterator(data_directory, fragment_prefix, ec)) {
        if (ec) return ec;
        if (!entry.is_regular_file()) continue;
        if (axiom::storage::fs::remove(entry.path(), ec)) removed_any = true;
        if (ec) return ec;
    }
    if (ec) return ec;
    return removed_any && sync_removals
        ? SyncDirectory(data_directory) : std::error_code{};
}

std::error_code AtomicReplaceBytes(const std::string& data_directory,
                                   const std::string& path,
                                   const uint8_t* data,
                                   size_t size) {
    const std::string tmp = path + ".tmp";
    const int fd = axiom::storage::open(tmp.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return std::error_code(errno, std::system_category());
    if (!WriteAll(fd, data, size) || axiom::storage::fsync(fd) != 0) {
        const int e = errno ? errno : EIO;
        axiom::storage::close(fd);
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    if (axiom::storage::close(fd) != 0) {
        const int e = errno;
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    std::error_code ec;
    axiom::storage::fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return ec;
    }
    return SyncDirectory(data_directory);
}

bool AddRunMetaEncodedBytes(uint64_t* total, uint64_t bytes) {
    if (*total > kMaxRunMetaBytes ||
        bytes > kMaxRunMetaBytes - *total)
        return false;
    *total += bytes;
    return true;
}

std::optional<uint64_t> RunMetaEncodedBytes(
    const BucketMetadata& metadata) {
    uint64_t bytes = 0;
    const auto add = [&](uint64_t amount) {
        return AddRunMetaEncodedBytes(&bytes, amount);
    };
    if (!add(sizeof(kRunMetaMagic)) || !add(sizeof(uint32_t) * 2) ||
        !add(sizeof(uint8_t) * 8) || !add(sizeof(uint64_t) * 5))
        return std::nullopt;
    for (size_t i = 0; i < metadata.sstable_ids.size(); ++i) {
        if (!add(sizeof(uint64_t))) return std::nullopt;
    }
    for (const ChunkEntry& chunk : metadata.chunks) {
        if (!add(sizeof(uint64_t) * 4 + sizeof(uint32_t)) ||
            !add(static_cast<uint64_t>(chunk.compressed_data.size())))
            return std::nullopt;
    }
    for (const auto& separator : metadata.chunk_separators) {
        if (!add(sizeof(uint64_t)) ||
            !add(static_cast<uint64_t>(separator.size())))
            return std::nullopt;
    }
    for (const auto& range : metadata.published_key_ranges) {
        if (!add(sizeof(uint64_t)) ||
            !add(static_cast<uint64_t>(range.first.size())) ||
            !add(sizeof(uint64_t)) ||
            !add(static_cast<uint64_t>(range.second.size())))
            return std::nullopt;
    }
    const bool v8 = metadata.page_format != kLegacyPageFormat;
    if (!add(static_cast<uint64_t>(metadata.valid_pages_bitmap.size())) ||
        !add(2 * sizeof(uint32_t) + 2 * sizeof(uint64_t)) ||
        ((v8 || metadata.range_tombstones || metadata.file_number) && !add(3 * sizeof(uint64_t))) ||
        ((v8 || metadata.file_number) && !add(sizeof(uint64_t))) ||
        ((v8 || (metadata.file_number && metadata.point_max_seq != UINT64_MAX)) && !add(sizeof(uint64_t))) ||
        (v8 && !add(2 * sizeof(uint32_t))) ||
        !add(sizeof(uint64_t)))
        return std::nullopt;
    return bytes;
}

// This writer emits the versioned native-endian byte stream and trailing FNV
// checksum without assembling a second run-sized metadata image. Its
// only owned payload storage is a fixed 8 MiB staging buffer. Large resident
// fields (notably the valid-page bitmap and compressed fence blobs) can flow
// directly from the immutable metadata image to the file, so progressive
// publication never materializes another run-sized byte image.
class RunMetaStreamWriter {
public:
    explicit RunMetaStreamWriter(int fd)
        : fd_(fd), buffer_(kRunMetaWriteBufferBytes) {}

    template <typename T>
    bool AppendScalar(T value) {
        static_assert(std::is_integral_v<T>);
        return AppendPayload(reinterpret_cast<const uint8_t*>(&value),
                             sizeof(value));
    }

    bool AppendPayload(const uint8_t* data, size_t size) {
        if (size == 0) return true;
        checksum_ = ExtendRunMetaChecksum(checksum_, data, size);
        payload_bytes_ += static_cast<uint64_t>(size);

        while (size != 0) {
            if (used_ == 0 && size >= buffer_.size())
                return WriteAll(fd_, data, size);
            const size_t available = buffer_.size() - used_;
            const size_t copied = std::min(size, available);
            std::memcpy(buffer_.data() + used_, data, copied);
            used_ += copied;
            data += copied;
            size -= copied;
            if (used_ == buffer_.size() && !Flush()) return false;
        }
        return true;
    }

    bool Finish(uint64_t expected_encoded_bytes) {
        if (payload_bytes_ + sizeof(uint64_t) != expected_encoded_bytes)
            return false;
        if (!Flush()) return false;
        return WriteAll(fd_, reinterpret_cast<const uint8_t*>(&checksum_),
                        sizeof(checksum_));
    }

private:
    bool Flush() {
        if (used_ == 0) return true;
        if (!WriteAll(fd_, buffer_.data(), used_)) return false;
        used_ = 0;
        return true;
    }

    int fd_;
    RunMetadataIoBytes buffer_;
    size_t used_ = 0;
    uint64_t payload_bytes_ = 0;
    uint64_t checksum_ = kRunMetaChecksumSeed;
};

std::error_code ValidateConfiguredFenceFormat(const BucketMetadata& metadata,
                                              const char* operation) {
    const bool restart_mode = RestartFenceEnabled();
    for (size_t i = 0; i < metadata.chunks.size(); ++i) {
        const bool restart_blob =
            IsRestartFenceBlob(metadata.chunks[i].compressed_data);
        if (restart_blob == restart_mode) continue;
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "metadata", [&](std::ostream& log) {
            log << "[bucket_metadata] fence format mismatch during "
                      << operation << " in " << metadata.bucket_id
                      << " chunk=" << i << " configured="
                      << (restart_mode ? "restart" : "legacy") << " actual="
                      << (restart_blob ? "restart" : "legacy") << '\n';
        });
        return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    return {};
}

std::error_code SaveRunMetaImageAtomic(
    const BucketMetadata& metadata,
    const std::string& data_directory,
    const std::string& path,
    const char* operation) {
    PhaseTrace trace(path);
    if (!ValidRecordPageFormat(metadata.page_format, metadata.checksum_kind) ||
        metadata.file_number == UINT64_MAX)
        return std::make_error_code(std::errc::invalid_argument);
    if (metadata.point_max_seq != UINT64_MAX && metadata.point_max_seq > metadata.record_max_seq)
        return std::make_error_code(std::errc::invalid_argument);
    if (const std::error_code format =
            ValidateConfiguredFenceFormat(metadata, operation);
        format)
        return format;

    const std::optional<uint64_t> encoded_bytes =
        RunMetaEncodedBytes(metadata);
    if (!encoded_bytes.has_value())
        return std::make_error_code(std::errc::file_too_large);

    const auto& ranges = metadata.range_tombstones;
    if (ranges) {
        if (ranges->count() == 0 || metadata.record_format != 2 ||
            ranges->index().MinSequence() < metadata.record_base_seq ||
            ranges->index().MaxSequence() > metadata.record_max_seq ||
            metadata.record_max_seq > kMaxRecordSequence)
            return std::make_error_code(std::errc::invalid_argument);
        const std::string sidecar = RangeSidecarPath(
            data_directory, metadata.bucket_id, ranges->checksum());
        std::error_code ec;
        const bool exists = axiom::storage::fs::is_regular_file(sidecar, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return ec;
        if (!exists) {
            RangeTombstoneBytes bytes;
            const Status status = EncodeRangeTombstones(
                ranges->index(), kMaxRunMetaBytes, &bytes);
            if (!status.ok()) return RangeStatusError(status);
            if (ec = AtomicReplaceBytes(data_directory, sidecar, bytes.data(), bytes.size()))
                return ec;
        } else if (ec = SyncDirectory(data_directory)) {
            // A previous attempt may have renamed the file then failed its
            // directory sync. Establish the sidecar before the new commit.
            return ec;
        }
        // A sidecar is immutable and named by its complete canonical content.
        // Its file and rename were synced before any referring metadata. Reuse
        // avoids re-encoding/re-writing all ranges for every progressive seal.
    }

    const std::string tmp = path + ".tmp";
    const int fd = axiom::storage::open(tmp.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return std::error_code(errno, std::system_category());
    trace.Mark("rmeta-validate-open");
    RunMetaStreamWriter writer(fd);
    bool wrote = writer.AppendPayload(
        reinterpret_cast<const uint8_t*>(kRunMetaMagic),
        sizeof(kRunMetaMagic));
    // v8 always includes the v5-v7 fields, then the independent page codec.
    // Re-saving legacy runs preserves their old layout and metadata version.
    const bool v8 = metadata.page_format != kLegacyPageFormat;
    wrote = wrote && writer.AppendScalar<uint32_t>(v8 ? kRunMetaVersion : metadata.file_number ?
        (metadata.point_max_seq != UINT64_MAX ? 7 : 6) : ranges ? 5 : 4);
    wrote = wrote && writer.AppendScalar<uint32_t>(
        static_cast<uint32_t>(metadata.prefix_length));
    wrote = wrote && writer.AppendScalar<uint8_t>(
        metadata.leading_partial ? 1 : 0);
    for (unsigned i = 0; wrote && i < 7; ++i)
        wrote = writer.AppendScalar<uint8_t>(0);
    wrote = wrote && writer.AppendScalar<uint64_t>(
        metadata.sstable_ids.size());
    wrote = wrote && writer.AppendScalar<uint64_t>(metadata.chunks.size());
    wrote = wrote && writer.AppendScalar<uint64_t>(
        metadata.chunk_separators.size());
    wrote = wrote && writer.AppendScalar<uint64_t>(
        metadata.valid_pages_bitmap.size());
    wrote = wrote && writer.AppendScalar<uint64_t>(
        metadata.published_key_ranges.size());
    for (uint64_t sid : metadata.sstable_ids)
        wrote = wrote && writer.AppendScalar<uint64_t>(sid);
    for (const ChunkEntry& chunk : metadata.chunks) {
        wrote = wrote && writer.AppendScalar<uint64_t>(
            chunk.start_page_index);
        wrote = wrote && writer.AppendScalar<uint64_t>(chunk.end_page_index);
        wrote = wrote && writer.AppendScalar<uint64_t>(
            chunk.readable_end_page_index);
        wrote = wrote && writer.AppendScalar<uint32_t>(chunk.num_separators);
        wrote = wrote && writer.AppendScalar<uint64_t>(
            chunk.compressed_data.size());
        wrote = wrote && writer.AppendPayload(
            chunk.compressed_data.data(), chunk.compressed_data.size());
    }
    for (const auto& separator : metadata.chunk_separators) {
        wrote = wrote && writer.AppendScalar<uint64_t>(separator.size());
        wrote = wrote && writer.AppendPayload(separator.data(), separator.size());
    }
    for (const auto& range : metadata.published_key_ranges) {
        wrote = wrote && writer.AppendScalar<uint64_t>(range.first.size());
        wrote = wrote && writer.AppendPayload(range.first.data(),
                                              range.first.size());
        wrote = wrote && writer.AppendScalar<uint64_t>(range.second.size());
        wrote = wrote && writer.AppendPayload(range.second.data(),
                                              range.second.size());
    }
    wrote = wrote && writer.AppendPayload(
        metadata.valid_pages_bitmap.data(),
        metadata.valid_pages_bitmap.size());
    wrote = wrote && writer.AppendScalar<uint32_t>(metadata.record_format);
    wrote = wrote && writer.AppendScalar<uint64_t>(metadata.record_base_seq);
    wrote = wrote && writer.AppendScalar<uint64_t>(metadata.record_max_seq);
    wrote = wrote && writer.AppendScalar<uint32_t>(
        metadata.has_point_deletions | (metadata.has_multi_versions << 1) |
        (metadata.has_merge_operands << 2));
    if (v8 || ranges || metadata.file_number) {
        wrote = wrote && writer.AppendScalar<uint64_t>(ranges ? ranges->count() : 0);
        wrote = wrote && writer.AppendScalar<uint64_t>(ranges ? ranges->encoded_bytes() : 0);
        wrote = wrote && writer.AppendScalar<uint64_t>(ranges ? ranges->checksum() : 0);
    }
    if (v8 || metadata.file_number)
        wrote = wrote && writer.AppendScalar<uint64_t>(metadata.file_number);
    if (v8 || (metadata.file_number && metadata.point_max_seq != UINT64_MAX))
        wrote = wrote && writer.AppendScalar<uint64_t>(metadata.point_max_seq);
    if (v8) {
        wrote = wrote && writer.AppendScalar<uint32_t>(metadata.page_format);
        wrote = wrote && writer.AppendScalar<uint32_t>(metadata.checksum_kind);
    }
    wrote = wrote && writer.Finish(*encoded_bytes);
    trace.Mark("rmeta-stream", *encoded_bytes);
    const bool synced = wrote && axiom::storage::fsync(fd) == 0;
    trace.Mark("rmeta-fsync");
    if (!synced) {
        const int e = errno ? errno : EIO;
        axiom::storage::close(fd);
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    if (axiom::storage::close(fd) != 0) {
        const int e = errno;
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    std::error_code ec;
    axiom::storage::fs::rename(tmp, path, ec);
    trace.Mark("rmeta-close-rename");
    if (ec) {
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return ec;
    }
    return SyncDirectory(data_directory);
}

std::error_code ValidateCommittedSstableExtents(
    const std::string& data_directory, const BucketMetadata& metadata) {
    SstableReadExtents extents;
    if (const auto error = metadata.BuildSstableReadExtents(&extents))
        return error;
    for (const auto& extent : extents) {
        const std::string path = SstablePath(
            data_directory, metadata.bucket_id, extent.sstable_id,
            metadata.file_number);
        struct stat st {};
        if (axiom::storage::stat(path.c_str(), &st) != 0) {
            const int failure = errno ? errno : EIO;
            // A committed image names every required physical file. Absence
            // is corruption, whereas an environmental stat error keeps its
            // original I/O status and must not authorize retirement.
            if (failure == ENOENT)
                return std::make_error_code(std::errc::illegal_byte_sequence);
            return std::error_code(failure, std::system_category());
        }
        if (!S_ISREG(st.st_mode) || st.st_size <= 0 ||
            st.st_size % kRecordPageBytes != 0 ||
            static_cast<uint64_t>(st.st_size) / kRecordPageBytes <
                extent.minimum_pages)
            return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    return {};
}

std::error_code LoadRunMetaImage(const std::string& data_directory,
                                 const std::string& bucket_id,
                                 const std::string& path,
                                 BucketMetadata* out,
                                 const RangeTombstoneImage::Ptr& shared_ranges = {}) {
    int fd = axiom::storage::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::error_code(errno, std::system_category());
    struct stat st {};
    if (axiom::storage::fstat(fd, &st) != 0 || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > kMaxRunMetaBytes) {
        const int e = errno ? errno : EIO;
        axiom::storage::close(fd);
        return std::error_code(e, std::system_category());
    }
    std::vector<uint8_t> buf(static_cast<size_t>(st.st_size));
    size_t got = 0;
    while (got < buf.size()) {
        const ssize_t n = axiom::storage::read(fd, buf.data() + got, buf.size() - got);
        if (n > 0) {
            got += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        axiom::storage::close(fd);
        return std::make_error_code(std::errc::io_error);
    }
    axiom::storage::close(fd);
    constexpr size_t kFixedV1 = sizeof(kRunMetaMagic) + sizeof(uint32_t) * 2 + 8 +
                                sizeof(uint64_t) * 4;
    if (buf.size() < kFixedV1 + sizeof(uint64_t) ||
        std::memcmp(buf.data(), kRunMetaMagic, sizeof(kRunMetaMagic)) != 0) {
        return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    uint64_t stored_checksum = 0;
    std::memcpy(&stored_checksum, buf.data() + buf.size() - sizeof(uint64_t),
                sizeof(uint64_t));
    if (RunMetaChecksum(buf.data(), buf.size() - sizeof(uint64_t)) != stored_checksum)
        return std::make_error_code(std::errc::illegal_byte_sequence);

    size_t off = sizeof(kRunMetaMagic);
    uint32_t version = 0, prefix = 0;
    uint8_t leading = 0;
    uint64_t nsst = 0, nchunk = 0, nsep = 0, nbitmap = 0, nranges = 0;
    if (!ConsumeScalar(buf, off, &version) ||
        (version < 1 || version > kRunMetaVersion) ||
        !ConsumeScalar(buf, off, &prefix) || prefix > 16 ||
        !ConsumeScalar(buf, off, &leading))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    // The first development build of v2 could snapshot a legacy metadata
    // object whose prefix_length field had never been initialized. All extant
    // writers use two-byte fences, so recover those images deterministically;
    // the in-struct default prevents creation of any new zero-prefix image.
    if (prefix == 0) prefix = 2;
    if (off > buf.size() || buf.size() - off < 7) return std::make_error_code(std::errc::illegal_byte_sequence);
    off += 7;
    if (!ConsumeScalar(buf, off, &nsst) || !ConsumeScalar(buf, off, &nchunk) ||
        !ConsumeScalar(buf, off, &nsep) || !ConsumeScalar(buf, off, &nbitmap) ||
        nsst > (1ULL << 32) || nchunk > (1ULL << 32) ||
        nsep > (1ULL << 32) || nbitmap > kMaxRunMetaBytes)
        return std::make_error_code(std::errc::illegal_byte_sequence);
    if (version >= 2 &&
        (!ConsumeScalar(buf, off, &nranges) || nranges > (1ULL << 20)))
        return std::make_error_code(std::errc::illegal_byte_sequence);

    // Bound every reservation by the bytes actually present, before allocating
    // decoded arrays. Format-wide maxima alone let a tiny checksummed image
    // request billions of elements. Consume conservative encoded minima; the
    // detailed decoder below still validates payloads and versioned trailers.
    if (off > buf.size() || buf.size() - off < sizeof(uint64_t))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    size_t remaining = buf.size() - off - sizeof(uint64_t); // final checksum
    const auto fits = [&](uint64_t count, size_t minimum_bytes) {
        if (count > remaining / minimum_bytes) return false;
        remaining -= static_cast<size_t>(count) * minimum_bytes;
        return true;
    };
    const size_t chunk_minimum = sizeof(uint64_t) * (version >= 3 ? 4 : 3) + sizeof(uint32_t);
    if (!fits(nsst, sizeof(uint64_t)) || !fits(nchunk, chunk_minimum) ||
        !fits(nsep, sizeof(uint64_t)) || !fits(nranges, 2 * sizeof(uint64_t)) || !fits(nbitmap, 1))
        return std::make_error_code(std::errc::illegal_byte_sequence);

    BucketMetadata parsed;
    parsed.bucket_id = bucket_id;
    const size_t dash = bucket_id.find('-');
    if (dash == std::string::npos) return std::make_error_code(std::errc::invalid_argument);
    try {
        parsed.bucket_number = std::stoull(bucket_id.substr(dash + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    parsed.prefix_length = prefix;
    parsed.leading_partial = leading != 0;
    parsed.sstable_ids.resize(static_cast<size_t>(nsst));
    for (uint64_t& sid : parsed.sstable_ids)
        if (!ConsumeScalar(buf, off, &sid))
            return std::make_error_code(std::errc::illegal_byte_sequence);
    parsed.chunks.reserve(static_cast<size_t>(nchunk));
    for (uint64_t i = 0; i < nchunk; ++i) {
        ChunkEntry c{};
        uint64_t compressed = 0;
        if (!ConsumeScalar(buf, off, &c.start_page_index) ||
            !ConsumeScalar(buf, off, &c.end_page_index) ||
            (version >= 3 &&
             !ConsumeScalar(buf, off, &c.readable_end_page_index)) ||
            !ConsumeScalar(buf, off, &c.num_separators) ||
            !ConsumeScalar(buf, off, &compressed) || compressed > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            compressed > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        c.compressed_data.assign(buf.begin() + static_cast<ptrdiff_t>(off),
                                 buf.begin() + static_cast<ptrdiff_t>(off + compressed));
        off += static_cast<size_t>(compressed);
        parsed.chunks.push_back(std::move(c));
    }
    parsed.chunk_separators.reserve(static_cast<size_t>(nsep));
    for (uint64_t i = 0; i < nsep; ++i) {
        uint64_t len = 0;
        if (!ConsumeScalar(buf, off, &len) || len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        parsed.chunk_separators.emplace_back(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + len));
        off += static_cast<size_t>(len);
    }
    parsed.published_key_ranges.reserve(static_cast<size_t>(nranges));
    for (uint64_t i = 0; i < nranges; ++i) {
        uint64_t first_len = 0, last_len = 0;
        if (!ConsumeScalar(buf, off, &first_len) || first_len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            first_len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        std::vector<uint8_t> first(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + first_len));
        off += static_cast<size_t>(first_len);
        if (!ConsumeScalar(buf, off, &last_len) || last_len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            last_len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        std::vector<uint8_t> last(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + last_len));
        off += static_cast<size_t>(last_len);
        parsed.published_key_ranges.emplace_back(std::move(first), std::move(last));
    }
    if (off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
        nbitmap > buf.size() - off - sizeof(uint64_t))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    parsed.valid_pages_bitmap.assign(
        buf.begin() + static_cast<ptrdiff_t>(off),
        buf.begin() + static_cast<ptrdiff_t>(off + nbitmap));
    off += static_cast<size_t>(nbitmap);
    uint32_t record_flags = 0;
    if (version >= 4 &&
        (!ConsumeScalar(buf, off, &parsed.record_format) ||
         !ConsumeScalar(buf, off, &parsed.record_base_seq) ||
         !ConsumeScalar(buf, off, &parsed.record_max_seq) ||
         !ConsumeScalar(buf, off, &record_flags) || record_flags > 7 ||
         ((record_flags & 6) && parsed.record_format != 2) ||
         (parsed.record_format != 1 && parsed.record_format != 2) ||
         parsed.record_base_seq > parsed.record_max_seq ||
         parsed.record_max_seq > ((uint64_t{1} << 56) - 1)))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    parsed.has_point_deletions = record_flags & 1;
    parsed.has_multi_versions = (record_flags >> 1) & 1;
    parsed.has_merge_operands = (record_flags >> 2) & 1;
    if (version >= 5) {
        uint64_t count = 0, bytes = 0, checksum = 0;
        if (!ConsumeScalar(buf, off, &count) ||
            !ConsumeScalar(buf, off, &bytes) ||
            !ConsumeScalar(buf, off, &checksum))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        if (count == 0) {
            if (version < 6 || bytes != 0 || checksum != 0)
                return std::make_error_code(std::errc::illegal_byte_sequence);
        } else {
            if (count > UINT32_MAX || bytes < 40 || bytes > kMaxRunMetaBytes ||
                parsed.record_format != 2)
                return std::make_error_code(std::errc::illegal_byte_sequence);
            if (shared_ranges && shared_ranges->count() == count &&
                shared_ranges->encoded_bytes() == bytes && shared_ranges->checksum() == checksum) {
                parsed.range_tombstones = shared_ranges;
            } else {
                RangeTombstoneBytes encoded;
                if (std::error_code ec = ReadBoundedFile(
                        RangeSidecarPath(data_directory, bucket_id, checksum), bytes, &encoded); ec)
                    return ec;
                if (encoded.size() != bytes)
                    return std::make_error_code(std::errc::illegal_byte_sequence);
                const Status status = RangeTombstoneImage::Decode(
                    Slice(encoded.data(), encoded.size()), kMaxRunMetaBytes - encoded.size(),
                    &parsed.range_tombstones);
                if (!status.ok()) return RangeStatusError(status);
                if (!parsed.range_tombstones || parsed.range_tombstones->count() != count ||
                    parsed.range_tombstones->checksum() != checksum)
                    return std::make_error_code(std::errc::illegal_byte_sequence);
            }
            if (parsed.range_tombstones->index().MinSequence() < parsed.record_base_seq ||
                parsed.range_tombstones->index().MaxSequence() > parsed.record_max_seq)
                return std::make_error_code(std::errc::illegal_byte_sequence);
        }
    }
    if (version >= 6 &&
        (!ConsumeScalar(buf, off, &parsed.file_number) || (version < 8 && parsed.file_number == 0) ||
         parsed.file_number == UINT64_MAX))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    if (version >= 7 &&
        (!ConsumeScalar(buf, off, &parsed.point_max_seq) ||
         (parsed.point_max_seq > parsed.record_max_seq && !(version >= 8 && parsed.point_max_seq == UINT64_MAX))))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    if (version >= 8 &&
        (!ConsumeScalar(buf, off, &parsed.page_format) ||
         !ConsumeScalar(buf, off, &parsed.checksum_kind) ||
         !ValidRecordPageFormat(parsed.page_format, parsed.checksum_kind)))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    if (off + sizeof(uint64_t) != buf.size() ||
        parsed.chunk_separators.size() + static_cast<size_t>(!parsed.chunks.empty()) != parsed.chunks.size() ||
        (parsed.chunks.empty() && std::any_of(
            parsed.valid_pages_bitmap.begin(), parsed.valid_pages_bitmap.end(),
            [](uint8_t byte) { return byte != 0; })))
        return std::make_error_code(std::errc::illegal_byte_sequence);

    if (const std::error_code format =
            ValidateConfiguredFenceFormat(parsed, "run-metadata recovery");
        format)
        return format;

    // Fragments reach this point before their local ordinal namespace is
    // rebased into the assembled run. Stat against those local chunk extents.
    if (const auto error = ValidateCommittedSstableExtents(data_directory, parsed))
        return error;
    *out = std::move(parsed);
    return {};
}

template <class Bytes>
std::error_code ReadBoundedFile(const std::string& path,
                                uint64_t max_bytes,
                                Bytes* out) {
    const int fd = axiom::storage::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::error_code(errno, std::system_category());
    struct stat st {};
    if (axiom::storage::fstat(fd, &st) != 0 || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > max_bytes) {
        const int e = errno ? errno : EFBIG;
        axiom::storage::close(fd);
        return std::error_code(e, std::system_category());
    }
    try {
        out->resize(static_cast<size_t>(st.st_size));
    } catch (const std::bad_alloc&) {
        axiom::storage::close(fd);
        return std::make_error_code(std::errc::not_enough_memory);
    }
    size_t got = 0;
    while (got < out->size()) {
        const ssize_t n = axiom::storage::read(fd, out->data() + got, out->size() - got);
        if (n > 0) {
            got += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        axiom::storage::close(fd);
        return std::make_error_code(std::errc::io_error);
    }
    if (axiom::storage::close(fd) != 0)
        return std::error_code(errno, std::system_category());
    return {};
}

std::error_code LoadRunMetaManifest(const std::string& data_directory,
                                    const std::string& bucket_id,
                                    BucketMetadata* out) {
    constexpr uint64_t kMaxManifestBytes =
        sizeof(kRunMetaManifestMagic) + sizeof(uint32_t) * 2ULL +
        sizeof(uint32_t) * static_cast<uint64_t>(kMaxRunMetaFragments) +
        sizeof(uint64_t);
    std::vector<uint8_t> bytes;
    if (std::error_code ec = ReadBoundedFile(
            RunMetaManifestPath(data_directory, bucket_id),
            kMaxManifestBytes, &bytes);
        ec)
        return ec;
    constexpr size_t kManifestFixed = sizeof(kRunMetaManifestMagic) +
                                      sizeof(uint32_t) * 2 +
                                      sizeof(uint64_t);
    if (bytes.size() < kManifestFixed ||
        std::memcmp(bytes.data(), kRunMetaManifestMagic,
                    sizeof(kRunMetaManifestMagic)) != 0)
        return std::make_error_code(std::errc::illegal_byte_sequence);
    uint64_t stored_checksum = 0;
    std::memcpy(&stored_checksum,
                bytes.data() + bytes.size() - sizeof(stored_checksum),
                sizeof(stored_checksum));
    if (RunMetaChecksum(bytes.data(), bytes.size() - sizeof(stored_checksum)) !=
        stored_checksum)
        return std::make_error_code(std::errc::illegal_byte_sequence);

    size_t offset = sizeof(kRunMetaManifestMagic);
    uint32_t version = 0;
    uint32_t count = 0;
    if (!ConsumeScalar(bytes, offset, &version) ||
        version != kRunMetaManifestVersion ||
        !ConsumeScalar(bytes, offset, &count) || count == 0 ||
        count > kMaxRunMetaFragments ||
        offset + static_cast<uint64_t>(count) * sizeof(uint32_t) +
                sizeof(uint64_t) != bytes.size())
        return std::make_error_code(std::errc::illegal_byte_sequence);
    std::vector<uint32_t> fragments(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (!ConsumeScalar(bytes, offset, &fragments[i]) ||
            (i != 0 && fragments[i] <= fragments[i - 1]))
            return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    BucketMetadata assembled;
    assembled.bucket_id = bucket_id;
    const size_t dash = bucket_id.find('-');
    if (dash == std::string::npos)
        return std::make_error_code(std::errc::invalid_argument);
    try {
        assembled.bucket_number = std::stoull(bucket_id.substr(dash + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    uint64_t base_slot = 0;
    uint64_t previous_sstable = 0;
    bool have_previous_sstable = false;
    const BucketMetadataBytes* previous_last = nullptr;
    assembled.published_key_ranges.reserve(fragments.size());
    for (size_t ordinal = 0; ordinal < fragments.size(); ++ordinal) {
        BucketMetadata fragment;
        if (std::error_code ec = LoadRunMetaImage(
                data_directory, bucket_id,
                RunMetaFragmentPath(data_directory, bucket_id,
                                    fragments[ordinal]),
                &fragment, assembled.range_tombstones);
            ec)
            return ec;
        if (fragment.leading_partial || fragment.sstable_ids.empty() ||
            fragment.published_key_ranges.size() != 1 ||
            fragment.chunk_separators.size() + static_cast<size_t>(!fragment.chunks.empty()) != fragment.chunks.size() ||
            (ordinal != 0 && fragment.prefix_length != assembled.prefix_length))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        if (ordinal == 0) {
            assembled.prefix_length = fragment.prefix_length;
            assembled.file_number = fragment.file_number;
            assembled.record_format = fragment.record_format;
            assembled.page_format = fragment.page_format;
            assembled.checksum_kind = fragment.checksum_kind;
            assembled.record_base_seq = fragment.record_base_seq;
            assembled.record_max_seq = fragment.record_max_seq;
            assembled.point_max_seq = fragment.point_max_seq;
            assembled.range_tombstones = fragment.range_tombstones;
        } else if (assembled.file_number != fragment.file_number ||
                   assembled.record_format != fragment.record_format ||
                   assembled.page_format != fragment.page_format ||
                   assembled.checksum_kind != fragment.checksum_kind ||
                   assembled.record_base_seq != fragment.record_base_seq ||
                   assembled.record_max_seq != fragment.record_max_seq) {
            return std::make_error_code(std::errc::illegal_byte_sequence);
        }
        assembled.has_point_deletions |= fragment.has_point_deletions;
        assembled.has_multi_versions |= fragment.has_multi_versions;
        assembled.has_merge_operands |= fragment.has_merge_operands;
        assembled.point_max_seq = std::max(assembled.point_max_seq, fragment.point_max_seq);
        if (bool(assembled.range_tombstones) != bool(fragment.range_tombstones) ||
            (assembled.range_tombstones && !assembled.range_tombstones->SameReference(
                *fragment.range_tombstones)))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        if (fragment.chunks.empty() && std::any_of(
                fragment.valid_pages_bitmap.begin(), fragment.valid_pages_bitmap.end(),
                [](uint8_t byte) { return byte != 0; }))
            return std::make_error_code(std::errc::illegal_byte_sequence);

        for (size_t i = 0; i < fragment.sstable_ids.size(); ++i) {
            const uint64_t sid = fragment.sstable_ids[i];
            if ((i != 0 && sid <= fragment.sstable_ids[i - 1]) ||
                (have_previous_sstable && sid <= previous_sstable))
                return std::make_error_code(std::errc::illegal_byte_sequence);
            previous_sstable = sid;
            have_previous_sstable = true;
        }
        const uint64_t part_slots = fragment.sstable_ids.size();
        constexpr uint64_t kBitmapBytesPerSstable =
            BucketMetadata::PAGES_PER_SSTABLE / 8;
        if (part_slots > kMaxRunMetaBytes / kBitmapBytesPerSstable ||
            base_slot > kMaxRunMetaBytes / kBitmapBytesPerSstable - part_slots)
            return std::make_error_code(std::errc::file_too_large);
        const uint64_t part_pages =
            part_slots * BucketMetadata::PAGES_PER_SSTABLE;
        const uint64_t base_pages =
            base_slot * BucketMetadata::PAGES_PER_SSTABLE;
        if (fragment.valid_pages_bitmap.size() >
            part_slots * kBitmapBytesPerSstable)
            return std::make_error_code(std::errc::illegal_byte_sequence);
        uint64_t previous_chunk_end = 0;
        bool have_previous_chunk = false;
        for (ChunkEntry& chunk : fragment.chunks) {
            if (chunk.start_page_index >= chunk.end_page_index ||
                chunk.end_page_index > part_pages ||
                (chunk.readable_end_page_index != 0 &&
                 (chunk.readable_end_page_index < chunk.end_page_index ||
                  chunk.readable_end_page_index > part_pages)) ||
                (have_previous_chunk &&
                 chunk.start_page_index < previous_chunk_end))
                return std::make_error_code(std::errc::illegal_byte_sequence);
            previous_chunk_end = chunk.end_page_index;
            have_previous_chunk = true;
            chunk.start_page_index += base_pages;
            chunk.end_page_index += base_pages;
            if (chunk.readable_end_page_index != 0)
                chunk.readable_end_page_index += base_pages;
            assembled.chunks.push_back(std::move(chunk));
        }

        auto& range = fragment.published_key_ranges.front();
        if (previous_last != nullptr && !fragment.chunks.empty()) {
            size_t different = 0;
            const size_t common = std::min(range.first.size(),
                                           previous_last->size());
            while (different < common &&
                   range.first[different] == (*previous_last)[different])
                ++different;
            assembled.chunk_separators.emplace_back(
                range.first.begin(),
                range.first.begin() + static_cast<ptrdiff_t>(
                    std::min(different + 1, range.first.size())));
        }
        for (auto& separator : fragment.chunk_separators)
            assembled.chunk_separators.push_back(std::move(separator));
        assembled.valid_pages_bitmap.insert(
            assembled.valid_pages_bitmap.end(),
            fragment.valid_pages_bitmap.begin(),
            fragment.valid_pages_bitmap.end());
        base_slot += part_slots;
        if (ordinal + 1 < fragments.size()) {
            assembled.valid_pages_bitmap.resize(
                static_cast<size_t>(base_slot * kBitmapBytesPerSstable), 0);
        }
        assembled.sstable_ids.insert(assembled.sstable_ids.end(),
                                     fragment.sstable_ids.begin(),
                                     fragment.sstable_ids.end());
        assembled.published_key_ranges.push_back(std::move(range));
        if (!fragment.chunks.empty())
            previous_last = &assembled.published_key_ranges.back().second;
    }
    if (assembled.chunk_separators.size() + static_cast<size_t>(!assembled.chunks.empty()) != assembled.chunks.size() ||
        !RunMetaEncodedBytes(assembled).has_value())
        return std::make_error_code(std::errc::illegal_byte_sequence);
    *out = std::move(assembled);
    return {};
}

}  // namespace

std::error_code BucketMetadata::BuildSstableReadExtents(
    SstableReadExtents* out) const {
    if (out == nullptr)
        return std::make_error_code(std::errc::invalid_argument);
    if (chunks.empty() && !fence_pointers_raw.empty())
        return std::make_error_code(std::errc::operation_not_supported);
    if (sstable_ids.size() > UINT64_MAX / PAGES_PER_SSTABLE)
        return std::make_error_code(std::errc::illegal_byte_sequence);
    const uint64_t capacity =
        static_cast<uint64_t>(sstable_ids.size()) * PAGES_PER_SSTABLE;
    SstableReadExtents built;
    if (sstable_ids.size() > built.max_size())
        return std::make_error_code(std::errc::not_enough_memory);
    try {
        built.resize(sstable_ids.size());
    } catch (const std::bad_alloc&) {
        return std::make_error_code(std::errc::not_enough_memory);
    }
    const auto add = [&](uint64_t begin, uint64_t end) {
        if (begin > end || end > capacity) return false;
        if (begin == end) return true;
        // During construction this field holds a global exclusive endpoint.
        // One prefix-max pass below propagates each interval across its SST
        // slots. Long overlapping continuation tails cannot multiply the work
        // by the number of files they cover, and no chunk ordering is assumed.
        auto& endpoint = built[static_cast<size_t>(begin / PAGES_PER_SSTABLE)]
                             .minimum_pages;
        endpoint = std::max(endpoint, end);
        return true;
    };
    for (const ChunkEntry& chunk : chunks) {
        if (chunk.start_page_index > chunk.end_page_index ||
            !add(chunk.start_page_index,
                 std::max(chunk.end_page_index, chunk.readable_end_page_index)))
            return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    uint64_t covered_end = 0;
    for (size_t ordinal = 0; ordinal < built.size(); ++ordinal) {
        auto& extent = built[ordinal];
        covered_end = std::max(covered_end, extent.minimum_pages);
        const uint64_t slot_begin =
            static_cast<uint64_t>(ordinal) * PAGES_PER_SSTABLE;
        extent.sstable_id = sstable_ids[ordinal];
        extent.minimum_pages = covered_end > slot_begin
            ? std::min<uint64_t>(PAGES_PER_SSTABLE, covered_end - slot_begin)
            : 0;
    }
    out->swap(built);
    return {};
}

// OLD VERSION - COMMENTED OUT
/*
std::error_code BucketMetadata::load_from_disk(
    const std::string& data_directory,
    const std::string& bucket_id_param) {
    
    this->bucket_id = bucket_id_param;
    
    // Extract bucket number from bucket_id (e.g., "bucket-0" -> 0)
    // Format: "bucket-<number>"
    size_t dash_pos = bucket_id_param.find('-');
    if (dash_pos == std::string::npos) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    try {
        bucket_number = std::stoull(bucket_id_param.substr(dash_pos + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Determine prefix_length from .vpmeta filename
    // Format: bucket-X-N.vpmeta where N is the prefix length
    // First, try to find the vpmeta file
    std::filesystem::path data_dir_path(data_directory);
    prefix_length = 2;  // Default to 2 if not found in filename
    
    for (const auto& entry : std::filesystem::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        std::string expected_suffix = ".vpmeta";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.find(expected_suffix) == filename.length() - expected_suffix.length()) {
            
            // Extract prefix length from filename (e.g., "bucket-0-2.vpmeta" -> 2)
            std::string middle_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - expected_suffix.length()
            );
            
            try {
                prefix_length = std::stoull(middle_part);
                break;
            } catch (...) {
                // Keep default of 2
            }
        }
    }
    
    // Load fence pointers from .bmeta file as flat array
    std::string bmeta_path = data_directory + "/" + bucket_id_param + ".bmeta";
    std::ifstream bmeta_file(bmeta_path, std::ios::binary);
    if (!bmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    // Get file size
    bmeta_file.seekg(0, std::ios::end);
    size_t bmeta_size = bmeta_file.tellg();
    bmeta_file.seekg(0, std::ios::beg);
    
    if (bmeta_size == 0) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Entry size = prefix_length + 4 bytes
    size_t entry_size = prefix_length + 4;
    size_t num_pages = bmeta_size / entry_size;
    if (bmeta_size % entry_size != 0) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Read all fence pointer data into flat array
    fence_pointers_raw.resize(bmeta_size);
    bmeta_file.read(reinterpret_cast<char*>(fence_pointers_raw.data()), bmeta_size);
    if (static_cast<size_t>(bmeta_file.gcount()) != bmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    bmeta_file.close();
    
    // Replace invalid pages' fence pointers with sentinels (all 0xFF in prefix)
    // This is done after loading valid pages bitmap
    
    // Load valid pages bitmap from .vpmeta file
    std::ostringstream vpmeta_oss;
    vpmeta_oss << data_directory << "/" << bucket_id_param << "-" << prefix_length << ".vpmeta";
    std::string vpmeta_path = vpmeta_oss.str();
    std::ifstream vpmeta_file(vpmeta_path, std::ios::binary);
    if (!vpmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    vpmeta_file.seekg(0, std::ios::end);
    size_t vpmeta_size = vpmeta_file.tellg();
    vpmeta_file.seekg(0, std::ios::beg);
    
    valid_pages_bitmap.resize(vpmeta_size);
    vpmeta_file.read(reinterpret_cast<char*>(valid_pages_bitmap.data()), vpmeta_size);
    if (static_cast<size_t>(vpmeta_file.gcount()) != vpmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    vpmeta_file.close();
    
    // Validate that vpmeta and bmeta have consistent page counts
    // Note: Sentinels for continuation pages are already written during flush,
    // so we don't need to mark them here - just read the data as-is
    size_t expected_pages_from_vpmeta = vpmeta_size * 8;
    if (expected_pages_from_vpmeta != num_pages) {
        // Adjust to the smaller of the two
        size_t min_pages = std::min(expected_pages_from_vpmeta, num_pages);
        fence_pointers_raw.resize(min_pages * entry_size);
        valid_pages_bitmap.resize((min_pages + 7) / 8);
    }
    
    // Old stuff - likely to be deleted
    // // Load prefix lengths from .plmeta file (keep packed format)
    // std::string plmeta_path = data_directory + "/" + bucket_id_param + ".plmeta";
    // std::ifstream plmeta_file(plmeta_path, std::ios::binary);
    // if (!plmeta_file.is_open()) {
    //     return std::make_error_code(std::errc::no_such_file_or_directory);
    // }
    
    // plmeta_file.seekg(0, std::ios::end);
    // size_t plmeta_size = plmeta_file.tellg();
    // plmeta_file.seekg(0, std::ios::beg);
    
    // // Read packed prefix lengths directly (2 bytes per 8 pages)
    // prefix_lengths.resize(plmeta_size);
    // plmeta_file.read(reinterpret_cast<char*>(prefix_lengths.data()), plmeta_size);
    // if (static_cast<size_t>(plmeta_file.gcount()) != plmeta_size) {
    //     return std::make_error_code(std::errc::io_error);
    // }
    // plmeta_file.close();
    
    // Scan for SSTable files and collect their IDs
    // Format: bucket-X-YYYY.sst where YYYY is hex SSTable ID
    sstable_ids.clear();
    
    for (const auto& entry : std::filesystem::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.substr(filename.length() - 4) == ".sst") {
            
            // Extract SSTable ID from filename (e.g., "bucket-0-0000.sst" -> 0)
            std::string sstable_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - 4
            );
            
            try {
                size_t parsed = 0;
                uint64_t sstable_id = std::stoull(sstable_part, &parsed, 16);
                if (parsed != sstable_part.size()) continue;
                sstable_ids.push_back(sstable_id);
            } catch (...) {
                // Skip invalid SSTable IDs
                continue;
            }
        }
    }
    
    // Sort SSTable IDs
    std::sort(sstable_ids.begin(), sstable_ids.end());
    
    // Build chunks for hierarchical binary search
    std::error_code chunk_error = build_chunks();
    if (chunk_error) {
        return chunk_error;
    }
    
    return std::error_code{};  // Success
}
*/

// NEW VERSION - Loads chunk-based fence pointer format
std::error_code BucketMetadata::save_runmeta_atomic(
    const std::string& data_directory) const {
    return SaveRunMetaImageAtomic(
        *this, data_directory, RunMetaPath(data_directory, bucket_id),
        "run-metadata publication");
}

std::error_code BucketMetadata::finalize_runmeta_atomic(
    const std::string& data_directory) const {
    PhaseTrace trace(bucket_id);
    if (std::error_code ec = save_runmeta_atomic(data_directory)) return ec;
    trace.Mark("commit-durable-rmeta");
    // The publication above includes both the file fsync and the directory
    // fsync of its rename. Never prune fragments if either operation fails.
    // No live state depends on the obsolete names staying deleted. Recovery
    // always prefers the now-durable .rmeta, even if all fragment unlinks are
    // lost on a crash. Later source invalidation retains its own directory
    // barrier before any SSTs are removed. Do not extend this optimization to
    // generic cleanup: only this API establishes durable supersession first.
    // Same-binary benchmark/rollback control. This only reinstates the old,
    // redundant cleanup barrier; it never disables a live-data barrier.
    const char* legacy_sync = std::getenv("AXIOM_RUNMETA_PRUNE_SYNC");
    const bool sync_removals = legacy_sync && legacy_sync[0] == '1';
    const std::error_code ec = RemoveRunMetaFragments(
        data_directory, bucket_id, sync_removals);
    trace.Mark("commit-remove-fragments");
    return ec;
}

std::optional<uint64_t> BucketMetadata::runmeta_encoded_bytes() const {
    return RunMetaEncodedBytes(*this);
}

std::error_code BucketMetadata::save_runmeta_fragment_atomic(
    const std::string& data_directory,
    uint32_t fragment_ordinal) const {
    return SaveRunMetaImageAtomic(
        *this, data_directory,
        RunMetaFragmentPath(data_directory, bucket_id, fragment_ordinal),
        "run-metadata fragment publication");
}

std::error_code BucketMetadata::save_runmeta_manifest_atomic(
    const std::string& data_directory,
    const std::string& bucket_id,
    const std::vector<uint32_t>& fragment_ordinals) {
    if (fragment_ordinals.empty() ||
        fragment_ordinals.size() > kMaxRunMetaFragments)
        return std::make_error_code(std::errc::invalid_argument);
    for (size_t i = 1; i < fragment_ordinals.size(); ++i) {
        if (fragment_ordinals[i] <= fragment_ordinals[i - 1])
            return std::make_error_code(std::errc::invalid_argument);
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(sizeof(kRunMetaManifestMagic) + sizeof(uint32_t) * 2 +
                  fragment_ordinals.size() * sizeof(uint32_t) +
                  sizeof(uint64_t));
    bytes.insert(bytes.end(), std::begin(kRunMetaManifestMagic),
                 std::end(kRunMetaManifestMagic));
    AppendScalar(&bytes, kRunMetaManifestVersion);
    AppendScalar(&bytes, static_cast<uint32_t>(fragment_ordinals.size()));
    for (uint32_t fragment : fragment_ordinals)
        AppendScalar(&bytes, fragment);
    AppendScalar(&bytes, RunMetaChecksum(bytes.data(), bytes.size()));
    return AtomicReplaceBytes(
        data_directory, RunMetaManifestPath(data_directory, bucket_id),
        bytes.data(), bytes.size());
}

std::error_code BucketMetadata::remove_runmeta_fragments(
    const std::string& data_directory,
    const std::string& bucket_id) {
    return RemoveRunMetaFragments(
        data_directory, bucket_id, /*sync_removals=*/true);
}

std::error_code BucketMetadata::remove_range_sidecars(
    const std::string& data_directory, const std::string& bucket_id,
    const RangeTombstoneImage::Ptr& keep) {
    std::error_code ec;
    bool removed = false;
    for (const auto& entry : axiom::storage::fs::directory_iterator(
             data_directory, bucket_id + ".rdel-", ec)) {
        if (ec) return ec;
        if (!entry.is_regular_file()) continue;
        if (keep && entry.path() == RangeSidecarPath(data_directory, bucket_id, keep->checksum()))
            continue;
        if (axiom::storage::fs::remove(entry.path(), ec)) removed = true;
        if (ec) return ec;
    }
    if (ec) return ec;
    return removed ? SyncDirectory(data_directory) : std::error_code{};
}

std::optional<BucketMetadata> BucketMetadata::trim_sstable_prefix(
    size_t sstable_count) const {
    if (sstable_count == 0) return *this;
    if (sstable_count > sstable_ids.size()) return std::nullopt;
    const uint64_t cut_pages = static_cast<uint64_t>(sstable_count) *
                               PAGES_PER_SSTABLE;
    size_t first_chunk = 0;
    while (first_chunk < chunks.size() &&
           chunks[first_chunk].end_page_index <= cut_pages)
        ++first_chunk;
    // A retained chunk may not depend on a base/fence page in a deleted SST.
    if (first_chunk < chunks.size() &&
        chunks[first_chunk].start_page_index < cut_pages)
        return std::nullopt;

    BucketMetadata trimmed;
    trimmed.bucket_id = bucket_id;
    trimmed.bucket_number = bucket_number;
    trimmed.fd_cache_incarnation = fd_cache_incarnation;
    trimmed.prefix_length = prefix_length;
    trimmed.record_format = record_format;
    trimmed.page_format = page_format;
    trimmed.checksum_kind = checksum_kind;
    trimmed.file_number = file_number;
    trimmed.physical_files = physical_files;
    trimmed.physical_view = physical_view;
    trimmed.published_max_seq = published_max_seq;
    trimmed.pending_compaction_max_seq = pending_compaction_max_seq;
    trimmed.record_base_seq = record_base_seq;
    trimmed.record_max_seq = record_max_seq;
    trimmed.point_max_seq = point_max_seq;
    trimmed.has_point_deletions = has_point_deletions;
    trimmed.has_multi_versions = has_multi_versions;
    trimmed.has_merge_operands = has_merge_operands;
    // Point-prefix retirement does not establish range coverage elsewhere.
    trimmed.range_tombstones = range_tombstones;
    trimmed.leading_partial = true;
    trimmed.sstable_ids.assign(
        sstable_ids.begin() + static_cast<ptrdiff_t>(sstable_count),
        sstable_ids.end());
    const size_t cut_fence_bytes = cut_pages * entry_size();
    if (cut_fence_bytes > fence_pointers_raw.size()) {
        if (!fence_pointers_raw.empty()) return std::nullopt;
    } else {
        trimmed.fence_pointers_raw.assign(
            fence_pointers_raw.begin() +
                static_cast<ptrdiff_t>(cut_fence_bytes),
            fence_pointers_raw.end());
    }
    const size_t cut_bitmap_bytes = sstable_count * (PAGES_PER_SSTABLE / 8);
    if (cut_bitmap_bytes > valid_pages_bitmap.size()) return std::nullopt;
    trimmed.valid_pages_bitmap.assign(
        valid_pages_bitmap.begin() +
            static_cast<ptrdiff_t>(cut_bitmap_bytes),
        valid_pages_bitmap.end());
    trimmed.chunks.assign(
        chunks.begin() + static_cast<ptrdiff_t>(first_chunk), chunks.end());
    for (ChunkEntry& c : trimmed.chunks) {
        c.start_page_index -= cut_pages;
        c.end_page_index -= cut_pages;
        c.readable_end_page_index =
            c.readable_end_page_index > cut_pages
                ? c.readable_end_page_index - cut_pages
                : 0;
    }
    const size_t sep_drop = std::min(first_chunk, chunk_separators.size());
    trimmed.chunk_separators.assign(
        chunk_separators.begin() + static_cast<ptrdiff_t>(sep_drop),
        chunk_separators.end());
    if (!trimmed.chunks.empty() &&
        trimmed.chunk_separators.size() + 1 != trimmed.chunks.size())
        return std::nullopt;
    if (trimmed.chunks.empty()) trimmed.chunk_separators.clear();
    trimmed.published_key_ranges = published_key_ranges;
    trimmed.CacheNumPagesForPublication();
    return trimmed;
}

std::error_code BucketMetadata::load_from_disk(
    const std::string& data_directory,
    const std::string& bucket_id_param) {

    const std::string runmeta_path =
        RunMetaPath(data_directory, bucket_id_param);
    std::error_code runmeta_ec;
    const bool have_runmeta = axiom::storage::fs::is_regular_file(
        runmeta_path, runmeta_ec);
    if (runmeta_ec == std::errc::no_such_file_or_directory)
        runmeta_ec.clear();
    if (runmeta_ec) return runmeta_ec;
    if (have_runmeta) {
        return LoadRunMetaImage(data_directory, bucket_id_param,
                                runmeta_path, this);
    }

    const std::string manifest_path =
        RunMetaManifestPath(data_directory, bucket_id_param);
    std::error_code manifest_ec;
    const bool have_manifest = axiom::storage::fs::is_regular_file(
        manifest_path, manifest_ec);
    if (manifest_ec == std::errc::no_such_file_or_directory)
        manifest_ec.clear();
    if (manifest_ec) return manifest_ec;
    if (have_manifest)
        return LoadRunMetaManifest(data_directory, bucket_id_param, this);
    
    this->bucket_id = bucket_id_param;
    file_number = 0;
    record_format = 1;
    page_format = kLegacyPageFormat;
    checksum_kind = kNoPageChecksum;
    record_base_seq = record_max_seq = 0;
    point_max_seq = UINT64_MAX;
    has_point_deletions = 0;
    has_multi_versions = 0;
    has_merge_operands = 0;
    range_tombstones.reset();
    
    // Extract bucket number from bucket_id (e.g., "bucket-0" -> 0)
    // Format: "bucket-<number>"
    size_t dash_pos = bucket_id_param.find('-');
    if (dash_pos == std::string::npos) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    try {
        bucket_number = std::stoull(bucket_id_param.substr(dash_pos + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Load chunk entries from .bmeta file
    // Format: [start_page (64-bit)][end_page (64-bit)][num_separators (32-bit)][compressed_length_varint][compressed_chunk_data]
    std::string bmeta_path = data_directory + "/" + bucket_id_param + ".bmeta";
    axiom::storage::ifstream bmeta_file(bmeta_path, std::ios::binary);
    if (!bmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    chunks.clear();
    
    // Read chunk entries until EOF
    while (bmeta_file.peek() != EOF && !bmeta_file.eof()) {
        ChunkEntry entry;
        
        // Read start_page (64-bit, little-endian)
        uint64_t start_page;
        bmeta_file.read(reinterpret_cast<char*>(&start_page), sizeof(uint64_t));
        if (bmeta_file.gcount() != sizeof(uint64_t)) {
            if (bmeta_file.gcount() == 0 && bmeta_file.eof()) {
                break;  // End of file, no error
            }
            return std::make_error_code(std::errc::io_error);
        }
        entry.start_page_index = start_page;
        
        // Read end_page (64-bit, little-endian)
        uint64_t end_page;
        bmeta_file.read(reinterpret_cast<char*>(&end_page), sizeof(uint64_t));
        if (bmeta_file.gcount() != sizeof(uint64_t)) {
            return std::make_error_code(std::errc::io_error);
        }
        entry.end_page_index = end_page;
        
        // Read num_separators (32-bit, little-endian)
        uint32_t num_separators;
        bmeta_file.read(reinterpret_cast<char*>(&num_separators), sizeof(uint32_t));
        if (bmeta_file.gcount() != sizeof(uint32_t)) {
            return std::make_error_code(std::errc::io_error);
        }
        entry.num_separators = num_separators;
        
        // Read compressed_length (varint)
        // We need to read bytes one at a time to decode the varint
        std::vector<uint8_t> varint_buffer;
        varint_buffer.reserve(VARINT_MAX_BYTES);
        for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
            uint8_t byte;
            bmeta_file.read(reinterpret_cast<char*>(&byte), 1);
            if (bmeta_file.gcount() != 1) {
                return std::make_error_code(std::errc::io_error);
            }
            varint_buffer.push_back(byte);
            // Check if this is the last byte of the varint (MSB is 0)
            if ((byte & 0x80) == 0) {
                break;
            }
        }
        
        // Decode varint
        auto [compressed_length, varint_bytes_read] = DecodeVarint(varint_buffer.data(), varint_buffer.size());
        if (varint_bytes_read == 0) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        // Read compressed_chunk_data
        entry.compressed_data.resize(compressed_length);
        bmeta_file.read(reinterpret_cast<char*>(entry.compressed_data.data()), compressed_length);
        if (static_cast<size_t>(bmeta_file.gcount()) != compressed_length) {
            return std::make_error_code(std::errc::io_error);
        }
        
        chunks.push_back(std::move(entry));
    }
    bmeta_file.close();

    if (const std::error_code format =
            ValidateConfiguredFenceFormat(*this, "split-metadata recovery");
        format)
        return format;
    
    // Load inter-chunk separators from .csmeta file
    // Format: [varint(length)][sep_bytes] for each separator, packed together
    std::string csmeta_path = data_directory + "/" + bucket_id_param + ".csmeta";
    axiom::storage::ifstream csmeta_file(csmeta_path, std::ios::binary);
    if (!csmeta_file.is_open()) {
        // If csmeta doesn't exist but we have chunks, that's an error
        // Otherwise, it's okay (backward compatibility with old format)
        if (!chunks.empty()) {
            return std::make_error_code(std::errc::no_such_file_or_directory);
        }
        // No chunks, so no separators needed - just continue
        chunk_separators.clear();
    } else {
        chunk_separators.clear();
        
        // Read separators until EOF
    while (csmeta_file.peek() != EOF && !csmeta_file.eof()) {
        // Read varint for separator length
        std::vector<uint8_t> varint_buffer;
        varint_buffer.reserve(VARINT_MAX_BYTES);
        for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
            uint8_t byte;
            csmeta_file.read(reinterpret_cast<char*>(&byte), 1);
            if (csmeta_file.gcount() != 1) {
                if (csmeta_file.gcount() == 0 && csmeta_file.eof()) {
                    break;  // End of file, no error
                }
                return std::make_error_code(std::errc::io_error);
            }
            varint_buffer.push_back(byte);
            // Check if this is the last byte of the varint (MSB is 0)
            if ((byte & 0x80) == 0) {
                break;
            }
        }
        
        // Decode varint
        auto [separator_length, varint_bytes_read] = DecodeVarint(varint_buffer.data(), varint_buffer.size());
        if (varint_bytes_read == 0) {
            if (csmeta_file.eof()) {
                break;  // End of file, no error
            }
            return std::make_error_code(std::errc::invalid_argument);
        }
        
        // Read separator bytes
        std::vector<uint8_t> separator;
        separator.resize(separator_length);
        csmeta_file.read(reinterpret_cast<char*>(separator.data()), separator_length);
        if (static_cast<size_t>(csmeta_file.gcount()) != separator_length) {
            return std::make_error_code(std::errc::io_error);
        }
        
        chunk_separators.push_back(std::move(separator));
    }
    csmeta_file.close();
    }
    
    // Load valid pages bitmap from .vpmeta file
    std::string vpmeta_path = data_directory + "/" + bucket_id_param + ".vpmeta";
    axiom::storage::ifstream vpmeta_file(vpmeta_path, std::ios::binary);
    if (!vpmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    vpmeta_file.seekg(0, std::ios::end);
    size_t vpmeta_size = vpmeta_file.tellg();
    vpmeta_file.seekg(0, std::ios::beg);
    
    valid_pages_bitmap.resize(vpmeta_size);
    vpmeta_file.read(reinterpret_cast<char*>(valid_pages_bitmap.data()), vpmeta_size);
    if (static_cast<size_t>(vpmeta_file.gcount()) != vpmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    vpmeta_file.close();
    
    // Scan for SSTable files and collect their IDs
    // Format: bucket-X-YYYY.sst where YYYY is hex SSTable ID
    std::filesystem::path data_dir_path(data_directory);
    sstable_ids.clear();
    
    for (const auto& entry : axiom::storage::fs::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.substr(filename.length() - 4) == ".sst") {
            
            // Extract SSTable ID from filename (e.g., "bucket-0-0000.sst" -> 0)
            std::string sstable_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - 4
            );
            
            try {
                size_t parsed = 0;
                uint64_t sstable_id = std::stoull(sstable_part, &parsed, 16);
                if (parsed != sstable_part.size()) continue;
                sstable_ids.push_back(sstable_id);
            } catch (...) {
                // Skip invalid SSTable IDs
                continue;
            }
        }
    }
    
    // Sort SSTable IDs
    std::sort(sstable_ids.begin(), sstable_ids.end());

    // Fence invariant validation — fail LOUDLY at load instead of as silent
    // one-in-10^5 read misses. Invariants the writers maintain by construction
    // (see close_current_chunk in flush/compaction):
    //   N chunks are joined by exactly N-1 inter-chunk separators, and every
    //   valid page belongs to a chunk (ranges tile the page space in order,
    //   except across a short sstable's unused address tail — see below).
    if (!chunks.empty()) {
        if (chunk_separators.size() + 1 != chunks.size()) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "metadata", [&](std::ostream& log) {
                log << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                          << ": " << chunks.size() << " chunks but "
                          << chunk_separators.size() << " inter-chunk separators" << std::endl;
            });
            return std::make_error_code(std::errc::illegal_byte_sequence);
        }
        uint64_t prev_end = chunks.front().start_page_index;
        for (const auto& c : chunks) {
            // Page indices are SST ordinal * PAGES_PER_SSTABLE + offset, so the
            // address space has a hole after every sstable that closes short of
            // PAGES_PER_SSTABLE pages. Partitioned merges produce these MID-RUN
            // by construction (each partition's last sstable is partial), so a
            // chunk may legally begin at the NEXT sstable's block base with the
            // previous chunk ending inside the block before it. Demanding dense
            // tiling there rejected healthy merge outputs, which silently cost
            // those buckets their fence seek (merge fell back to scanning from
            // the subset start) and their metadata at startup. Everything else
            // is still a violation: overlaps, gaps inside an sstable, and jumps
            // that skip a whole sstable all fail both branches.
            const bool contiguous = (c.start_page_index == prev_end);
            const bool sstable_boundary =
                (c.start_page_index % PAGES_PER_SSTABLE == 0) &&
                (prev_end < c.start_page_index) &&
                (prev_end > c.start_page_index - PAGES_PER_SSTABLE);
            if (!(contiguous || sstable_boundary) ||
                c.end_page_index < c.start_page_index) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "metadata", [&](std::ostream& log) {
                    log << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                              << ": chunk ranges do not tile (chunk [" << c.start_page_index
                              << "," << c.end_page_index << ") after end " << prev_end << ")" << std::endl;
                });
                return std::make_error_code(std::errc::illegal_byte_sequence);
            }
            prev_end = c.end_page_index;
        }
        const size_t total_pages = valid_pages_bitmap.size() * 8;
        if (chunks.back().end_page_index > total_pages) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "metadata", [&](std::ostream& log) {
                log << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                          << ": last chunk ends at " << chunks.back().end_page_index
                          << " beyond bitmap capacity " << total_pages << std::endl;
            });
            return std::make_error_code(std::errc::illegal_byte_sequence);
        }
    }

    return ValidateCommittedSstableExtents(data_directory, *this);
}

// OLD VERSION - COMMENTED OUT - No longer needed with new chunk-based format
// Chunks are now loaded directly from disk in load_from_disk()
/*
std::error_code BucketMetadata::build_chunks() {
    chunks.clear();
    
    size_t num_pages = this->num_pages();
    if (num_pages == 0) {
        return std::error_code{};  // No pages, no chunks needed
    }
    
    // Helper function to extract fence pointer data into ChunkEntry fields
    auto extract_fence_pointer = [&](size_t page_index, uint8_t* prefix_out, 
                                      uint32_t* diff_depth_out, uint8_t* differentiator_out,
                                      uint8_t* prefix_length_out) -> bool {
        if (page_index >= num_pages || !is_page_valid(page_index)) {
            return false;
        }
        
        size_t offset = get_fence_pointer_offset(page_index);
        
        // Old stuff - likely to be deleted
        // // Get actual prefix length for this page (stored value + 1)
        // uint8_t page_prefix_len = get_prefix_length_value(page_index) + 1;
        // *prefix_length_out = page_prefix_len;
        
        // Copy prefix bytes (zero out unused bytes)
        for (size_t i = 0; i < 4; i++) {
            if (i < page_prefix_len && i < prefix_length) {
                prefix_out[i] = fence_pointers_raw[offset + i];
            } else {
                prefix_out[i] = 0;
            }
        }
        
        // Extract diff_depth (3 bytes, big-endian)
        *diff_depth_out = get_diff_depth(page_index);
        
        // Extract differentiator
        *differentiator_out = get_differentiator(page_index);
        
        return true;
    };
    
    // Target chunk size (number of pages)
    // Chunks must be at least this size, but can be larger if overflow pages extend them
    static constexpr size_t TARGET_CHUNK_SIZE = 64;
    
    // Iterate through pages to build chunks
    size_t current_page = 0;
    
    while (current_page < num_pages) {
        // Find next valid base page (start of new chunk)
        while (current_page < num_pages && !is_page_valid(current_page)) {
            current_page++;
        }
        
        if (current_page >= num_pages) {
            break;  // No more valid pages
        }
        
        // Start of chunk
        size_t chunk_start = current_page;
        
        // Extract start fence pointer
        ChunkEntry chunk;
        if (!extract_fence_pointer(chunk_start, chunk.start_prefix, &chunk.start_diff_depth,
                                   &chunk.start_differentiator, &chunk.start_prefix_length)) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        chunk.start_page_index = chunk_start;
        
        // Build chunk: add pages until we reach at least target size
        // Chunks can exceed target size only if overflow pages extend them
        size_t chunk_end = chunk_start;
        size_t pages_in_chunk = 1;
        size_t next_page = chunk_start + 1;
        
        while (next_page < num_pages) {
            if (is_page_valid(next_page)) {
                // This is a base page
                if (pages_in_chunk >= TARGET_CHUNK_SIZE) {
                    // We've reached target size at a base page - end chunk here
                    break;
                }
                // Add this base page to chunk (we're still below target size)
                chunk_end = next_page;
                pages_in_chunk++;
                next_page++;
            } else {
                // This is an overflow page - must include ALL overflow pages for the current base page
                // Include all consecutive overflow pages
                while (next_page < num_pages && !is_page_valid(next_page)) {
                    chunk_end = next_page;
                    pages_in_chunk++;
                    next_page++;
                }
                // Now we've included all overflow pages
                // If we're at/above target size and the next page is a base page, end chunk
                if (pages_in_chunk >= TARGET_CHUNK_SIZE && next_page < num_pages && is_page_valid(next_page)) {
                    // We're at/above target size and hit a base page - end chunk here
                    break;
                }
                // Otherwise, continue (we're still below target size, so keep adding pages)
            }
        }
        
        // chunk_end is now the last page in this chunk
        chunk.end_page_index = chunk_end;
        
        // Extract end fence pointer (start fence pointer of next chunk, or sentinel for last chunk)
        size_t next_chunk_start = next_page;  // Next page after chunk end
        
        // Find the actual next base page for the end fence pointer
        while (next_chunk_start < num_pages && !is_page_valid(next_chunk_start)) {
            next_chunk_start++;
        }
        
        if (next_chunk_start < num_pages) {
            // Extract fence pointer from next chunk's start page
            if (!extract_fence_pointer(next_chunk_start, chunk.end_prefix, &chunk.end_diff_depth,
                                       &chunk.end_differentiator, &chunk.end_prefix_length)) {
                return std::make_error_code(std::errc::invalid_argument);
            }
        } else {
            // Last chunk: use sentinel value (all 0xFF)
            for (size_t i = 0; i < 4; i++) {
                chunk.end_prefix[i] = 0xFF;
            }
            chunk.end_diff_depth = 0xFFFFFF;  // Max 3-byte value
            chunk.end_differentiator = 0xFF;
            chunk.end_prefix_length = 4;  // Use max prefix length for sentinel
        }
        
        // Add chunk to vector
        chunks.push_back(chunk);
        
        // Move to next chunk (start at the next base page after this chunk)
        current_page = next_chunk_start;
    }
    
    return std::error_code{};  // Success
}
*/

} // namespace axiom
