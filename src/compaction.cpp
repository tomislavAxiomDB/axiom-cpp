#include "sep_compress.h"   // separator-stream codec knob (read-path Huffman table cost)
#include "storage_io.h"
#include "flush_io_retry.h"
#include "storage_fd_guard.h"
#include "fence_restart.h"
#include "compaction.h"
#include "merge_accumulator.h"
#include "merge_operator_registry.h"
#include "compaction_filter_registry.h"
#include "record_page.h"
#include "version_group_seek.h"
#include "io_retry.h"
#include <pthread.h>
#include "sorted_run_reader.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "file_number_allocator.h"
#include "physical_run_lifetime.h"
#include "varint.h"
#include "trl_map.h"
#include "trl_segment_io.h"
#include "run_metadata_io.h"
#include "async_page_writer.h"
#include "phase_trace.h"
#include "io_account.h"
#include "memtable.h"
#include "memtable_budget.h"
#include "flush_sort_executor.h"
#include "compaction_executor.h"
#include "compaction_read_pipeline.h"
#include "compaction_route_pipeline.h"
#include "coalesced_publication.h"
#include "published_route_sort.h"
#include "streaming_route_journal.h"
#include "streaming_route_batch_reader.h"
#include "route_extent_reader.h"
#include "streaming_route_admission.h"
#include "merge_cursor_tournament.h"
#include "byte_key_order.h"
#include "weighted_reader_buffers.h"
#include "run_generation.h"
#include "heap_accounting.h"
#include "vma_name.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <cerrno>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <utility>
#include <filesystem>
#include <fstream>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <exception>
#include <array>
#include <numeric>
#include <zstd.h>

namespace axiom {

namespace {
std::atomic<uint64_t> g_weighted_reader_ranges{0};
std::atomic<uint64_t> g_range_whole_jobs{0}, g_range_whole_runs{0};
std::atomic<uint64_t> g_range_skipped_pages{0}, g_range_boundary_records{0};
std::atomic<uint64_t> g_range_retired_routes{0};

// Thread creation or executor admission refused new work. Latch before
// joining the successfully accepted prefix so retained I/O can drain.
// This helper does not classify exceptions from unreviewed TRL mutations.
[[noreturn]] void FailCompactionException(std::exception_ptr failure,
                                        const char* site) {
    try {
        std::rethrow_exception(failure);
    } catch (const IoShutdownError& error) {
        FailIoTerminal(error.code().value(), site);
    } catch (const CompactionStopped&) {
        throw;
    } catch (const std::system_error& error) {
        FailIoTerminal(error.code().value(), site);
    } catch (const std::bad_alloc&) {
        FailIoTerminal(ENOMEM, site);
    } catch (...) {
        FailIoTerminal(EIO, site);
    }
}

void RemoveCompactionArtifact(const std::string& path, const char* site) {
    std::error_code error;
    if (InjectIoFailure(site)) error = std::error_code(errno ? errno : EIO, std::system_category());
    else axiom::storage::fs::remove(path, error);
    // A failed namespace mutation must stop before physical inputs/IDs are
    // retired. Reopen reconciles the last durable registry and output image.
    if (error) FailIoTerminal(error.value(), site);
}

// A fence may name an older version of the lower-bound key. Rewind before
// taking an SST subset, so the subset cannot exclude that key's newest value.
// One page and one descriptor are reused; no per-key seek index is retained.
void RewindCompactionVersionGroup(const BucketMetadata& metadata,
                                 const std::vector<std::string>& paths,
                                 const std::vector<uint8_t>& key,
                                 size_t& candidate, size_t source_sst_begin = 0) {
    struct PageReader {
        alignas(4096) uint8_t bytes[4096];
        int fd = -1;
        size_t file = SIZE_MAX;
        ~PageReader() { if (fd >= 0) axiom::storage::close(fd); }
    } reader;
    const auto read = [&](size_t page, bool) -> const uint8_t* {
        const size_t file = source_sst_begin + page / BucketMetadata::PAGES_PER_SSTABLE;
        if (file >= paths.size()) return nullptr;
        if (reader.file != file) {
            if (reader.fd >= 0) axiom::storage::close(reader.fd);
            reader.fd = -1;
            for (uint64_t attempt = 0;;) {
                reader.fd = axiom::storage::open(paths[file].c_str(), O_RDONLY | O_DIRECT);
                if (reader.fd >= 0) break;
                const int e = errno ? errno : EIO;
                if (IoErrnoIsBug(e) || e == ENOENT)
                    throw std::system_error(e, std::generic_category(), "version-group seek open");
                IoRetryBackoff("version-group-seek-open", e, ++attempt, paths[file].c_str());
            }
            reader.file = file;
        }
        for (uint64_t attempt = 0;;) {
            IoScope io(IoAccount::kCompactRead, sizeof(reader.bytes), 1, CurrentIoMaxTransferBytes());
            const ssize_t n = axiom::storage::pread(reader.fd, reader.bytes,
                sizeof(reader.bytes), static_cast<off_t>(
                    page % BucketMetadata::PAGES_PER_SSTABLE * sizeof(reader.bytes)));
            io.Settle(n);
            if (n == static_cast<ssize_t>(sizeof(reader.bytes))) {
                if (!VerifyRecordPage(reader.bytes, metadata.page_format)) {
                    if (current_io_retry_context) {
                        current_io_retry_context->BeginFailure(EILSEQ);
                    }
                    throw IoShutdownError(EILSEQ);
                }
                return reader.bytes;
            }
            if (n >= 0) return nullptr;
            const int e = errno ? errno : EIO;
            if (e == EINTR) continue;
            if (IoErrnoIsBug(e))
                throw std::system_error(e, std::generic_category(), "version-group seek read");
            IoRetryBackoff("version-group-seek-read", e, ++attempt, paths[file].c_str());
        }
    };
    if (!RewindVersionGroup(metadata, key.data(), key.size(), candidate, read))
        throw std::runtime_error("invalid version group at compaction lower bound");
}

// One authority for admission AND the pre-Open check. A weighted range spends
// precisely this former uniform payload total, including its spare chunks.
uint64_t CompactionReaderResidentBytes(size_t count, bool prefetch,
                                      size_t chunk_bytes) {
    const size_t each = SortedRunReader::ResidentBufferBytes(prefetch, chunk_bytes);
    if (each == 0 || (count != 0 && each > UINT64_MAX / count))
        throw std::overflow_error("compaction reader workspace overflows");
    return static_cast<uint64_t>(each) * count;
}
}  // namespace

uint64_t WeightedCompactionReaderRangeCount() {
    return g_weighted_reader_ranges.load(std::memory_order_relaxed);
}

RangeDeletionStats GetRangeDeletionStats() {
    return {g_range_whole_jobs.load(std::memory_order_relaxed),
            g_range_whole_runs.load(std::memory_order_relaxed),
            g_range_skipped_pages.load(std::memory_order_relaxed),
            g_range_boundary_records.load(std::memory_order_relaxed),
            g_range_retired_routes.load(std::memory_order_relaxed)};
}

bool UpperCompactionFusionFits(uint64_t upstream_bytes, uint64_t lower_bytes,
                              uint32_t lower_fanout) {
    return lower_fanout != 0 && upstream_bytes != 0 &&
           upstream_bytes <= lower_bytes / lower_fanout;
}

size_t UpperCompactionFusionReadChunkBytes(size_t ordinary_inputs,
                                         size_t fused_inputs,
                                         size_t ordinary_chunk_bytes) {
    constexpr size_t page = 4096;
    if (ordinary_inputs == 0 || fused_inputs < ordinary_inputs ||
        ordinary_chunk_bytes < page || ordinary_chunk_bytes % page != 0)
        return 0;
    using Wide = unsigned __int128;
    // Retain one page per range outside the reader payload for the bounded
    // fused-input tournament (at most 2 KiB), including a grouped promotion
    // whose input count already fits the ordinary allowance. Prefetch doubles the saved
    // payload allowance as well, so this never borrows route memory.
    const size_t bytes = static_cast<size_t>(
        (Wide{ordinary_chunk_bytes} * ordinary_inputs - page) / fused_inputs);
    return bytes - bytes % page;
}

bool BottomRouteMutationRequired(
    bool stable_refresh_active,
    int resident_input_idx,
    const std::vector<size_t>& contributing_input_indexes,
    const std::vector<uint8_t>& routed_inputs) {
    if (stable_refresh_active || resident_input_idx < 0) return true;

    bool resident_contributed = false;
    for (size_t input_idx : contributing_input_indexes) {
        if (input_idx == static_cast<size_t>(resident_input_idx)) {
            resident_contributed = true;
            continue;
        }
        if (input_idx < routed_inputs.size() && routed_inputs[input_idx])
            return true;
    }
    return !resident_contributed;
}

namespace {

constexpr size_t kPageSize = 4096;
constexpr size_t kCompactionWritePages = 256;
constexpr size_t kCompactionWriteBuffersPerRange = 8;
constexpr size_t kCompactionWriteBytesPerRange =
    kPageSize * kCompactionWritePages * kCompactionWriteBuffersPerRange;
using RouteProducerFills = TrackedHeapVector<
    uint16_t, TrackedHeapTag::kRouteProducerStaging>;
using RouteProducerHashes = TrackedHeapVector<
    uint64_t, TrackedHeapTag::kRouteProducerStaging>;
using RouteProducerMasks = TrackedHeapVector<
    uint8_t, TrackedHeapTag::kRouteProducerStaging>;

// Reuse same validation as flush: pages_before_flush constraints
bool ValidateFlushParams(size_t pages_before_flush, std::error_code& error) {
    if (pages_before_flush == 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if (pages_before_flush > 16384) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((pages_before_flush & (pages_before_flush - 1)) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((pages_before_flush % 8) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if ((16384 % pages_before_flush) != 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    return true;
}

uint16_t BucketIdToNumber(const std::string& bucket_id) {
    size_t dash_pos = bucket_id.find('-');
    if (dash_pos == std::string::npos) return 0;
    try {
        return static_cast<uint16_t>(std::stoull(bucket_id.substr(dash_pos + 1)));
    } catch (...) {
        return 0;
    }
}

// Unlink an SST file and its associated .trl file (same path with .sst replaced by .trl).
void UnlinkSstAndTrl(const std::string& sst_path) {
    std::error_code ec;
    axiom::storage::fs::remove(sst_path, ec);
    if (sst_path.size() >= 4 && sst_path.compare(sst_path.size() - 4, 4, ".sst") == 0) {
        std::string trl_path = sst_path.substr(0, sst_path.size() - 4) + ".trl";
        axiom::storage::fs::remove(trl_path, ec);
    }
}

void RetireSstAndTrl(const std::string& path, const std::shared_ptr<PhysicalRunFiles>& files) {
    if (!files) { UnlinkSstAndTrl(path); return; }
    if (const auto error = files->RetirePath(path))
        throw std::system_error(error, "retire physical SST " + path);
}

// Discover SST paths for a bucket: scan data_directory for bucket_id-*.sst, sort by hex id
bool DiscoverRunPaths(const std::string& data_directory,
                      const std::string& bucket_id,
                      std::vector<std::string>& sst_paths,
                      std::string& vpmeta_path,
                      std::error_code& error) {
    sst_paths.clear();
    vpmeta_path = data_directory + "/" + bucket_id + ".vpmeta";
    std::error_code ec;
    if (!axiom::storage::fs::exists(vpmeta_path, ec)) {
        error = std::make_error_code(std::errc::no_such_file_or_directory);
        return false;
    }
    std::vector<std::pair<uint64_t, std::string>> id_and_path;
    for (const auto& entry : axiom::storage::fs::directory_iterator(data_directory, ec)) {
        if (!entry.is_regular_file()) continue;
        std::string name = entry.path().filename().string();
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sst") != 0) continue;
        size_t last_dash = name.rfind('-');
        if (last_dash == std::string::npos) continue;
        std::string bid = name.substr(0, last_dash);
        if (bid != bucket_id) continue;
        std::string hex_id = name.substr(last_dash + 1, name.size() - last_dash - 5);
        uint64_t id = 0;
        try {
            id = std::stoull(hex_id, nullptr, 16);
        } catch (...) {
            continue;
        }
        id_and_path.push_back({id, entry.path().string()});
    }
    std::sort(id_and_path.begin(), id_and_path.end(),
              [](const std::pair<uint64_t, std::string>& a, const std::pair<uint64_t, std::string>& b) {
                  return a.first < b.first;
              });
    for (const auto& p : id_and_path)
        sst_paths.push_back(p.second);
    if (sst_paths.empty()) {
        error = std::make_error_code(std::errc::no_such_file_or_directory);
        return false;
    }
    return true;
}

struct RunCursor {
    std::unique_ptr<SortedRunReader> reader;
    SortedRunReader::RecordView disk_record;
    // Only cross-refill/oversized records use these existing owned buffers.
    // Contiguous disk records borrow the reader's current chunk until Advance.
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    const MemtableSnapshot* memory = nullptr;
    size_t memory_pos = 0;
    // Rank is the input's durable operation-sequence frontier. Shards of one
    // memory generation share a rank; sequence_number then resolves duplicates
    // within that generation exactly as FlushMemtables does. Sequence ranking
    // is required because concurrent flushes may leave disk/memory holes in an
    // otherwise complete L0 generation.
    uint64_t recency_rank = 0;
    // Fixed per-cursor cache, never a per-record array. Refresh before a
    // newly borrowed reader view can participate in either selector.
    uint64_t key_prefix = 0;
    bool has_current = false;

    bool IsMemory() const { return memory != nullptr; }
    MemSpan Key() const {
        if (memory != nullptr) return (*memory)[memory_pos].key();
        return {disk_record.key_data, static_cast<uint32_t>(disk_record.key_size)};
    }
    MemSpan Value() const {
        if (memory != nullptr) return (*memory)[memory_pos].value();
        return {disk_record.value_data, static_cast<uint32_t>(disk_record.value_size)};
    }
    uint64_t Sequence() const {
        return memory != nullptr ? memory->Sequence((*memory)[memory_pos]) : disk_record.sequence;
    }
    RecordType Type() const {
        return memory != nullptr ? (*memory)[memory_pos].type() : disk_record.type;
    }
    bool Advance() {
        bool available;
        if (memory != nullptr) {
            ++memory_pos;
            available = memory_pos < memory->size();
        } else {
            available = reader->NextView(disk_record, key, value);
            if (!available && reader->Status()) {
                // Never let a damaged cursor look exhausted to the selector:
                // progressive publication may already own a verified prefix.
                // The existing terminal-error unwind joins all borrowed I/O
                // and route owners and preserves unconsumed durable sources.
                if (current_io_retry_context) {
                    current_io_retry_context->BeginFailure(reader->Status().value());
                }
                throw IoShutdownError(reader->Status().value());
            }
        }
        RefreshKeyPrefix(available);
        return available;
    }
    void RefreshKeyPrefix(bool available) {
        if (available) {
            const MemSpan key = Key();
            key_prefix = detail::KeyPrefix8(key.data, key.len);
        } else {
            key_prefix = 0;
        }
    }
};

int CompareMemSpan(const MemSpan& a, const MemSpan& b) {
    return detail::CompareKeyBytes(a.data, a.len, b.data, b.len);
}

int CompareCursorKeys(const RunCursor& a, const RunCursor& b) {
    if (a.key_prefix != b.key_prefix) return a.key_prefix < b.key_prefix ? -1 : 1;
    const MemSpan ak = a.Key();
    const MemSpan bk = b.Key();
    return detail::CompareKeyBytesAfterPrefix(a.key_prefix, ak.data, ak.len,
                                             b.key_prefix, bk.data, bk.len);
}

int CompareCursorBound(const RunCursor& cursor, uint64_t bound_prefix,
                       const std::vector<uint8_t>& bound) {
    if (cursor.key_prefix != bound_prefix) return cursor.key_prefix < bound_prefix ? -1 : 1;
    const MemSpan key = cursor.Key();
    return detail::CompareKeyBytesAfterPrefix(cursor.key_prefix, key.data, key.len,
                                             bound_prefix, bound.data(), bound.size());
}

bool MemSpanLessVector(const MemSpan& a, const std::vector<uint8_t>& b) {
    return CompareMemSpan(a, {b.data(), static_cast<uint32_t>(b.size())}) < 0;
}

// One input run for a partition merge: the sstable files this partition's
// reader opens (Stage B: a contiguous subset of one run's sstables) plus the
// run's vpmeta. Discovery stays with the caller -- it also owns input-file
// deletion at commit -- so the merge body never rescans the directory.
struct PartitionInputRun {
    uint32_t record_format = kLegacyRecordFormat;
    uint32_t page_format = kLegacyPageFormat;
    uint32_t checksum_kind = kNoPageChecksum;
    uint64_t record_base_seq = 0;
    uint64_t legacy_sequence = 0;
    std::vector<std::string> sst_paths;
    std::string vpmeta_path;
    // Subset opens mid-run: the first sstable may begin with a straddler tail
    // (a record started in the preceding, not-opened sstable) — the previous
    // partition's responsibility; skip to the first fresh record.
    bool skip_leading_partial = false;
    // First page of the opened subset to actually read. Derived by the caller
    // from the input run's fence pointers so the partition does not read-and-
    // discard its way up to the lower bound. 0 = start at the subset's first
    // page (previous behavior).
    uint64_t start_page = 0;
    // A complete-cohort range proof owns route retirement separately. Keep
    // paths for durable source invalidation but never open the merge cursor.
    bool discard_entire_run = false;
    // Index of sst_paths[0] in the source run's current live metadata. Used by
    // the durable seal frontier to translate a partition-local cursor into a
    // run-global, chunk-safe retirement prefix.
    size_t source_sst_begin = 0;
    // Original ordinal extents stay stable as progressive publication replaces
    // input_metadata with a rebased suffix. Share only this compact snapshot:
    // retaining the original fence image would defeat prefix memory release.
    std::shared_ptr<const SstableReadExtents> source_extents;
    // A memory cursor has no files, vpmeta, or old TRL route. The pointed-to
    // snapshot is owned by CompactRuns and outlives every partition worker.
    const MemtableSnapshot* memory_snapshot = nullptr;
    uint64_t recency_rank = 0;
    // Performance estimate only; never an I/O boundary or retirement frontier.
    // Count physical chunk-page intersections, not sparse SST-ID slot holes.
    uint64_t reader_page_weight = 0;
};

// An empty point stream can be retired even when snapshots/WAL coverage retain
// its range image. Otherwise prove coverage from the first record and final
// record-start page, only when no point history is required. The bounded reader
// never scans the interior. I/O errors fail compaction, never prove emptiness.
bool CanDiscardWholePointRun(const PartitionInputRun& run, const BucketMetadata& md,
                         const RangeTombstoneIndex* ranges, bool retain_points,
                         OptionalCompactionIo* io, uint64_t& boundary_records,
                         std::error_code& error) {
    if (run.sst_paths.empty()) return true;
    const uint64_t maximum = md.record_format == kTypedRecordFormat
        ? md.record_max_seq : run.legacy_sequence;
    // A marker-only run may own the empty SST produced by an earlier merge.
    // Its sequence envelope describes the markers, not any point version.
    // Verify that empty point stream before using sequence age to reject the
    // fast path; otherwise the zero-route cohort enters a provenance kernel
    // whose population contract requires at least one point route.
    if ((retain_points || ranges == nullptr || ranges->MaxSequence() <= maximum) &&
        (!md.chunks.empty() || !md.fence_pointers_raw.empty())) return false;
    SortedRunReader reader;
    const auto open = [&](uint64_t page) {
        if (reader.Open(run.sst_paths, run.vpmeta_path, true, page, false, nullptr,
                        kPageSize, io, run.record_format, run.record_base_seq,
                        run.legacy_sequence, run.page_format, run.checksum_kind,
                        current_diagnostic_context, run.source_extents.get(),
                        run.source_sst_begin)) return true;
        error = reader.Status();
        if (!error) error = std::make_error_code(std::errc::io_error);
        return false;
    };
    if (!open(0)) return false;
    std::vector<uint8_t> first, key, value;
    if (!reader.Next(first, value)) {
        error = reader.Status();
        return !error; // A valid, physically empty run.
    }
    ++boundary_records;
    if (retain_points || ranges == nullptr || ranges->MaxSequence() <= maximum) return false;
    // Union adjacent/overlapping newer markers in sorted-begin order. Borrow
    // endpoints from the immutable job owner; no fragmented history or copies.
    Slice covered_end;
    bool covered = false;
    const Slice first_key(first.data(), first.size());
    for (size_t i = 0; i < ranges->size(); ++i) {
        const auto marker = *ranges->Entry(i);
        if (marker.sequence <= maximum) continue;
        if (marker.begin.compare(covered ? covered_end : first_key) > 0) break;
        if (marker.end.compare(first_key) <= 0) continue;
        if (!covered || marker.end.compare(covered_end) > 0) covered_end = marker.end;
        covered = true;
    }
    if (!covered) return false;
    // The valid-page bitmap identifies record starts, unlike physical page
    // count, which also includes continuation tails and sparse SST-slot gaps.
    size_t last_start = md.num_pages();
    while (last_start != 0 && !md.is_page_valid(last_start - 1)) --last_start;
    if (last_start == 0) return false;
    --last_start;
    reader.Close();
    if (!open(last_start)) return false;
    bool saw_last = false;
    while (reader.Next(key, value)) {
        ++boundary_records;
        saw_last = true;
        if (Slice(key.data(), key.size()).compare(covered_end) >= 0) return false;
    }
    error = reader.Status();
    return !error && saw_last;
}

// In-band route relocation is driven by the output's readable frontier, not
// by a second scan after the merge.  A partition retains only hashes whose
// records have not yet entered a published, closed output chunk.  `masks`
// stores one exact contributor bit per routed input cursor and is packed at
// mask_bytes per hash.
struct InlineRouteSlice {
    std::vector<uint64_t> hashes;
    std::vector<uint8_t> masks;
    uint64_t end_page = 0;  // exclusive page containing the last record byte
};

// Cross-partition publication state for the new in-band protocol.  Partition
// output files use disjoint key ranges and sstable-id blocks, but every
// snapshot must describe their currently readable union atomically.  Route
// mutation remains partition-local after that publication boundary.
struct InlineRouteTransfer {
    struct LockProfile {
        std::atomic<uint64_t> acquisitions{0};
        std::atomic<uint64_t> contended{0};
        std::atomic<uint64_t> wait_ns{0};
        std::atomic<uint64_t> hold_ns{0};
        std::atomic<uint64_t> resident_entries_read{0};
        std::atomic<uint64_t> result_entries_written{0};
        std::atomic<uint64_t> allocated_bytes{0};
        std::atomic<uint64_t> inplace_chunks{0};
        std::atomic<uint64_t> inplace_newcomers{0};
        std::atomic<uint64_t> inplace_allocation_bytes_avoided{0};
        std::atomic<uint64_t> stream_chunks{0};
        // Fixed per-transfer controls, not per-record routing memory. These
        // counters establish that lazy splitting actually consumed newcomers
        // and stayed inside its already-admitted overlap/debt allowance.
        std::atomic<uint64_t> split_fused_parents{0};
        std::atomic<uint64_t> split_fused_newcomers{0};
        std::atomic<uint64_t> split_fused_resident_entries{0};
        std::atomic<uint64_t> split_fused_peak_bytes{0};
        std::atomic<uint64_t> split_fused_limit_bytes{0};
    };
    static_assert(sizeof(LockProfile) <= 128,
                  "route profiles must fit the existing 4 KiB control allowance");

    struct PerPart {
        BucketMetadataVector<ChunkEntry> chunks;
        BucketMetadataVector<BucketMetadataBytes> separators;
        BucketMetadataVector<uint64_t> sstable_ids;
        BucketMetadataBytes valid_pages;
        std::vector<uint8_t> first_key;
        std::vector<uint8_t> last_key;
        bool any = false;
        uint32_t has_point_deletions = 0;
        uint32_t has_multi_versions = 0;
        uint32_t has_merge_operands = 0;
        uint64_t point_max_seq = 0;
    };

    struct Domain {
        std::vector<uint64_t> hashes;
        std::vector<uint8_t> masks;
        // At most one task for a hash domain may mutate TRL chunks at once.
        // Later readable frontiers accumulate here and are consolidated into
        // the successor task instead of queueing another rebuild of the same
        // chunks behind the first one.
        bool active = false;
        bool blocked_by_active = false;
        std::chrono::steady_clock::time_point blocked_since;
        // Streaming queues pending work on disk; only admitted consumers own
        // item-scaled RAM. The journal itself has two fixed direct-I/O blocks.
        std::unique_ptr<detail::StreamingRouteJournal> stream_journal;
        std::unique_ptr<std::mutex> stream_append_mutex;
        size_t stream_partial_target = 0; // route_mutex; stable blocked header
    };
    static_assert(sizeof(Domain) + sizeof(detail::StreamingRouteJournal) +
                      sizeof(std::mutex) < 4096,
                  "streaming domain controls must fit their existing allowance");

    detail::CoalescedPublication publication{PhaseTrace::Enabled()};
    uint64_t publish_enable_ns = 0; // publication leader; phase tracing only
    std::vector<PerPart> parts;
    std::mutex route_mutex;
    std::condition_variable journal_released;
    std::vector<Domain> domains;
    std::string output_bucket_id;
    uint16_t output_bucket_number = 0;
    uint16_t output_value = 0;
    uint64_t output_max_seq = 0;
    uint64_t output_file_number = 0;
    uint32_t record_format = kLegacyRecordFormat;
    uint64_t record_base_seq = 0;
    RangeTombstoneImage::Ptr range_tombstones;
    std::vector<uint16_t> input_values;
    std::vector<uint8_t> routed_inputs;
    std::function<void(BucketMetadata)> publish;
    TRLMap* map = nullptr;
    CompactionRoutePipeline* route_pipeline = nullptr;
    CompactionRoutePipeline::BatchHandle route_batch;
    // CompactRuns' explicit invocation owner also exists for direct callers
    // without a route pipeline. Its lifetime encloses every accepted task.
    IoRetryContext* retry_context = current_io_retry_context;
    size_t mask_bytes = 0;
    unsigned domain_bits = 0;
    bool stable_reuse_possible = false;
    bool has_discard_bit = false;
    bool refresh_stable_routes = false;
    int32_t deferred_source_level = -1;
    uint64_t task_target_bytes = 0;
    uint64_t involved_entries = 0;
    uint64_t transient_limit_bytes = 0;
    uint64_t working_fixed_reserve_bytes = 0;
    uint64_t journal_limit_bytes = 0;
    size_t producer_slice_records = 0;
    bool drain_domains = false;  // protected by route_mutex
    std::atomic<bool> output_readable{false};
    std::atomic<uint64_t> journal_bytes{0};
    std::atomic<uint64_t> journal_waiters{0};
    std::atomic<uint64_t> working_bytes{0};
    std::atomic<uint64_t> peak_journal_bytes{0};
    std::atomic<uint64_t> peak_working_bytes{0};
    std::atomic<uint64_t> peak_total_route_bytes{0};
    std::atomic<uint64_t> output_routes{0};
    std::atomic<uint64_t> source_routes{0};
    std::atomic<uint64_t> inserted_routes{0};
    std::atomic<uint64_t> reused_routes{0};
    std::atomic<uint64_t> refreshed_routes{0};
    std::atomic<uint64_t> fused_routes{0};
    std::atomic<uint64_t> removed_routes{0};
    std::atomic<uint64_t> deferred_routes{0};
    std::atomic<uint64_t> frontiers{0};
    std::atomic<uint64_t> tasks{0};
    std::atomic<uint64_t> backpressure_ns{0};
    std::atomic<uint64_t> width_freeze_wait_ns{0};
    std::atomic<uint64_t> domain_predecessor_wait_ns{0};
    std::atomic<uint64_t> domain_predecessor_waits{0};
    std::atomic<uint64_t> group_ns{0};
    std::atomic<uint64_t> insert_ns{0};
    std::atomic<uint64_t> fused_ns{0};
    std::atomic<uint64_t> refresh_ns{0};
    std::atomic<uint64_t> remove_ns{0};
    LockProfile insert_locks;
    LockProfile fused_locks;
    LockProfile remove_locks;
    uint64_t drain_ns = 0;
    uint64_t drain_start_bytes = 0;
    uint64_t drain_start_domains = 0;
    bool streaming = false;
    // Published after stream_error under route_mutex; successful producer
    // flushes need not acquire that mutex just to check for an exception.
    std::atomic<bool> stream_error_ready{false};
    uint64_t stream_fixed_bytes = 0;
    uint64_t stream_active_bytes = 0; // route_mutex
    size_t stream_capacity = 0;
    // Same one-word-per-producer storage; consumers acquire each independently
    // published frontier without taking the admission mutex or copying arrays.
    std::vector<std::atomic<uint64_t>> stream_frontiers;
    uint64_t stream_watermark = 0; // minimum published relative page, route_mutex
    uint64_t stream_bound_ns = 0;
    uint64_t stream_bound_calls = 0;
    std::atomic<uint64_t> stream_scatter_wait_ns{0};
    std::atomic<uint64_t> stream_scatter_ns{0};
    size_t stream_active = 0;
    size_t stream_active_lanes = 0; // route_mutex, including queued inner plans
    size_t stream_partial_cursor = 0; // fair partial-batch admission, route_mutex
    uint64_t stream_partial_tasks = 0;
    uint64_t stream_partial_records = 0;
    size_t stream_peak_active = 0;
    uint32_t stream_destination_bpe = 0;
    uint64_t stream_destination_chunks = 0;
    unsigned stream_mutation_prefix_bits = 0;
    bool stream_inner_parallel_enabled = false;
    std::atomic<uint64_t> stream_inner_batches{0};
    std::atomic<uint64_t> stream_inner_tasks{0};
    std::atomic<uint64_t> stream_inner_expanded_batches{0};
    std::atomic<uint64_t> stream_inner_sixteen_batches{0};
    std::atomic<uint64_t> stream_inner_max_lanes{0};
    std::atomic<uint64_t> stream_inner_partition_ns{0};
    std::atomic<uint64_t> stream_fill_ns{0};
    std::atomic<uint64_t> stream_fill_read_ns{0};
    std::atomic<uint64_t> stream_fill_transpose_ns{0};
    std::atomic<uint64_t> stream_parallel_fill_batches{0};
    std::atomic<uint64_t> stream_fill_max_lanes{0};
    std::atomic<uint64_t> stream_fill_scratch_peak{0};
    std::atomic<uint64_t> stream_fill_disk_bytes{0};
    std::atomic<size_t> stream_producers_finished{0};
    std::atomic<uint64_t> stream_overlapped_tasks{0};
    std::atomic<uint64_t> stream_early_blocks{0};
    std::atomic<uint64_t> stream_early_records{0};
    uint64_t stream_ram_tail_blocks = 0; // route_mutex, after all appenders finish
    std::exception_ptr stream_error;

    void ReleaseStreamingStorage() {
        if (stream_active_bytes != 0 || stream_active != 0 ||
            stream_active_lanes != 0) std::abort();
        for (auto& domain : domains) domain.stream_journal.reset();
        if (stream_fixed_bytes != 0 && route_pipeline != nullptr)
            route_pipeline->ReleaseRouteMemory(stream_fixed_bytes, 0, 0);
        stream_fixed_bytes = 0;
    }
    ~InlineRouteTransfer() {
        // Keep arena ownership alive through all submitted consumers even if
        // a producer or a final conservation check reports an exception.
        if (route_pipeline != nullptr && route_batch) {
            try { route_pipeline->Wait(route_batch); }
            catch (const IoShutdownError&) {}
            catch (const CompactionStopped&) {}
            catch (...) { std::abort(); }
        }
        ReleaseStreamingStorage();
        for (auto& domain : domains) {
            if (domain.active) std::abort();
            std::vector<uint64_t>{}.swap(domain.hashes);
            std::vector<uint8_t>{}.swap(domain.masks);
        }
        // Producer-local slices and all consumers have gone. Release the
        // remaining journal credit only after freeing its actual allocations.
        const uint64_t journal = journal_bytes.exchange(0, std::memory_order_relaxed);
        if (route_pipeline != nullptr && journal != 0)
            route_pipeline->ReleaseRouteMemory(journal, 0, 0);
    }
};

static_assert(sizeof(std::atomic<uint64_t>) == sizeof(uint64_t),
              "streaming scatter counters must preserve their word allowance");
static_assert(sizeof(InlineRouteTransfer) <= 4096,
              "streaming transfer controls must fit their existing allowance");

struct InlineRouteWork {
    std::vector<uint64_t> hashes;
    std::vector<uint8_t> masks;
    uint64_t owned_bytes = 0;
    // A producer buffer can be handed over without allocating a second copy.
    // Such a buffer has no known hash prefix; TRLMap's chunk locks still own
    // every mutation, just as they do for ordinary domain-specific work.
    bool whole_hash_space = false;
    uint64_t* stream_hashes = nullptr;
    uint8_t* stream_masks = nullptr;
    size_t stream_count = 0;
    void* stream_mapping = MAP_FAILED;
    size_t stream_mapping_bytes = 0;
    ExternalRouteInnerPlan stream_inner_plan;
    size_t stream_ordinary_inner_lanes = 1;
    void ReleaseStreamingBuffer() {
        if (stream_mapping != MAP_FAILED) {
            ::munmap(stream_mapping, stream_mapping_bytes);
            stream_mapping = MAP_FAILED;
        }
    }
    ~InlineRouteWork() { ReleaseStreamingBuffer(); }
};

static void AccountInlineRouteScratch(InlineRouteTransfer* transfer,
                                      uint64_t bytes) noexcept {
    if (bytes != 0 && transfer->route_pipeline != nullptr)
        transfer->route_pipeline->AccountRouteMemory(bytes, 0, 0);
}

static void ReleaseInlineRouteScratch(InlineRouteTransfer* transfer,
                                      uint64_t bytes) noexcept {
    if (bytes != 0 && transfer->route_pipeline != nullptr)
        transfer->route_pipeline->ReleaseRouteMemory(bytes, 0, 0);
}

static void ReleaseInlineRouteWork(
    InlineRouteTransfer* transfer,
    const std::shared_ptr<InlineRouteWork>& work,
    bool route_mutex_held = false) {
    const uint64_t owned_bytes = work->owned_bytes;
    if (owned_bytes == 0) return;
    std::vector<uint64_t>{}.swap(work->hashes);
    std::vector<uint8_t>{}.swap(work->masks);
    work->owned_bytes = 0;

    const uint64_t prior = transfer->journal_bytes.fetch_sub(
        owned_bytes, std::memory_order_relaxed);
    if (prior < owned_bytes) std::abort();
    ReleaseInlineRouteScratch(transfer, owned_bytes);

    // The waiter announces itself while holding route_mutex and rechecks the
    // predicate before sleeping. A completion that observes that announcement
    // takes the same mutex before notifying, so it cannot slip between the
    // recheck and condition_variable::wait. Completions remain lock-free when
    // no producer is actually waiting.
    if (transfer->journal_waiters.load(std::memory_order_acquire) == 0)
        return;
    if (route_mutex_held) {
        transfer->journal_released.notify_all();
    } else {
        std::lock_guard<std::mutex> lock(transfer->route_mutex);
        transfer->journal_released.notify_all();
    }
}

static void UpdateInlinePeak(std::atomic<uint64_t>& peak, uint64_t value) {
    uint64_t observed = peak.load(std::memory_order_relaxed);
    while (value > observed &&
           !peak.compare_exchange_weak(observed, value,
                                       std::memory_order_relaxed)) {}
}

static void AccumulateInlineLockProfile(
    InlineRouteTransfer::LockProfile& aggregate,
    const TRLMap::PublishedChunkLockStats& sample) {
    aggregate.acquisitions.fetch_add(
        sample.acquisitions, std::memory_order_relaxed);
    aggregate.contended.fetch_add(sample.contended, std::memory_order_relaxed);
    aggregate.wait_ns.fetch_add(sample.wait_ns, std::memory_order_relaxed);
    aggregate.hold_ns.fetch_add(sample.hold_ns, std::memory_order_relaxed);
    aggregate.resident_entries_read.fetch_add(sample.resident_entries_read, std::memory_order_relaxed);
    aggregate.result_entries_written.fetch_add(sample.result_entries_written, std::memory_order_relaxed);
    aggregate.allocated_bytes.fetch_add(sample.allocated_bytes, std::memory_order_relaxed);
    aggregate.inplace_chunks.fetch_add(sample.inplace_chunks, std::memory_order_relaxed);
    aggregate.inplace_newcomers.fetch_add(sample.inplace_newcomers, std::memory_order_relaxed);
    aggregate.inplace_allocation_bytes_avoided.fetch_add(
        sample.inplace_allocation_bytes_avoided, std::memory_order_relaxed);
    aggregate.stream_chunks.fetch_add(sample.stream_chunks, std::memory_order_relaxed);
    aggregate.split_fused_parents.fetch_add(
        sample.split_fused_parents, std::memory_order_relaxed);
    aggregate.split_fused_newcomers.fetch_add(
        sample.split_fused_newcomers, std::memory_order_relaxed);
    aggregate.split_fused_resident_entries.fetch_add(
        sample.split_fused_resident_entries, std::memory_order_relaxed);
    UpdateInlinePeak(aggregate.split_fused_peak_bytes,
                     sample.split_fused_peak_bytes);
    UpdateInlinePeak(aggregate.split_fused_limit_bytes,
                     sample.split_fused_limit_bytes);
}

// route_mutex must be held. This is the interval for which newly published
// frontier data could not become a task solely because an earlier task owned
// the same high-hash domain. It excludes ordinary below-target accumulation
// after the predecessor has completed.
static void FinishInlineDomainPredecessorWaitLocked(
    InlineRouteTransfer& transfer, InlineRouteTransfer::Domain& domain) {
    if (!domain.blocked_by_active) return;
    transfer.domain_predecessor_wait_ns.fetch_add(
        static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - domain.blocked_since).count()),
        std::memory_order_relaxed);
    transfer.domain_predecessor_waits.fetch_add(1, std::memory_order_relaxed);
    domain.blocked_by_active = false;
}

static uint64_t InlineDomainBytes(const InlineRouteTransfer::Domain& domain) {
    return domain.hashes.capacity() * sizeof(uint64_t) +
           domain.masks.capacity() * sizeof(uint8_t);
}

struct InlineWorkingGuard {
    InlineRouteTransfer* transfer;
    uint64_t bytes = 0;

    void Add(uint64_t amount) {
        if (amount == 0) return;
        if (bytes > UINT64_MAX - amount) std::abort();
        bytes += amount;
        const uint64_t prior = transfer->working_bytes.fetch_add(
            amount, std::memory_order_relaxed);
        if (prior > UINT64_MAX - amount) std::abort();
        AccountInlineRouteScratch(transfer, amount);
        const uint64_t live = prior + amount;
        UpdateInlinePeak(transfer->peak_working_bytes, live);
        const uint64_t journal = transfer->journal_bytes.load(
            std::memory_order_relaxed);
        UpdateInlinePeak(transfer->peak_total_route_bytes,
                         journal > UINT64_MAX - live
                             ? UINT64_MAX : journal + live);
    }

    ~InlineWorkingGuard() {
        if (bytes == 0) return;
        const uint64_t prior = transfer->working_bytes.fetch_sub(
            bytes, std::memory_order_relaxed);
        if (prior < bytes) std::abort();
        ReleaseInlineRouteScratch(transfer, bytes);
    }
};

static void ExecuteInlineRouteWork(
    InlineRouteTransfer* transfer,
    const std::shared_ptr<InlineRouteWork>& work,
    bool route_mutex_held_on_return = false) {
    struct JournalReleaseGuard {
        InlineRouteTransfer* transfer;
        const std::shared_ptr<InlineRouteWork>& work;
        bool route_mutex_held;
        ~JournalReleaseGuard() {
            ReleaseInlineRouteWork(transfer, work, route_mutex_held);
        }
    } release_guard{transfer, work, route_mutex_held_on_return};
    // Declared before every charged workspace so those allocations destruct
    // before the aggregate live-working counter is released.
    InlineWorkingGuard working_guard{transfer};
    const size_t record_count = transfer->streaming
        ? work->stream_count : work->hashes.size();
    uint64_t* const record_hashes = transfer->streaming
        ? work->stream_hashes : work->hashes.data();
    uint8_t* const record_masks = transfer->streaming
        ? work->stream_masks : work->masks.data();

    const auto group_begin = std::chrono::steady_clock::now();
    // Scratch depends on output cardinality and the fixed number of provenance
    // slots, not on the number of set contributor bits. Relocation itself
    // classifies those bits and proves removed == sources - retained; the old
    // caller-side source count scanned every mask immediately before that same
    // scan solely to check a value the primitive had just computed.
    const uint64_t scratch = TRLMap::PublishedRelocationScratchUpperBound(
        record_count, transfer->mask_bytes,
        transfer->stable_reuse_possible, transfer->streaming);
    if (scratch == UINT64_MAX) std::abort();
    // Streaming reserves scratch, duplicate debt, and chunk replacement
    // overlap together BEFORE dispatch. Do not charge that workspace twice.
    if (!transfer->streaming) working_guard.Add(scratch);
    const auto counted = std::chrono::steady_clock::now();

    // The task owns one high-hash domain and runs after the corresponding
    // output bytes were published. Geometry is frozen across the paired
    // mutations. For each source value/alias class, exact provenance consumes
    // every physical contributor except the one stable-output witness retained
    // by the primitive, so any unprocessed contributor leaves positive source
    // multiplicity.
    try {
        const auto width_freeze_begin = std::chrono::steady_clock::now();
        auto width_freeze = transfer->map->AcquireSweepWidthFreeze();
        transfer->width_freeze_wait_ns.fetch_add(
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - width_freeze_begin).count()),
            std::memory_order_relaxed);
        const uint64_t count_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                counted - group_begin).count());
        transfer->group_ns.fetch_add(count_ns, std::memory_order_relaxed);
        auto relocate_range = [&](size_t begin, size_t end, unsigned known_prefix_bits) {
            if (begin == end) return;
            TRLMap::PublishedRelocationStats stats;
            try {
                stats = transfer->map->RelocatePublishedHashBatchWidthFrozen(
                    record_hashes + begin, record_masks + begin * transfer->mask_bytes,
                    end - begin, transfer->mask_bytes, transfer->output_value,
                    transfer->input_values, transfer->deferred_source_level,
                    transfer->streaming, known_prefix_bits, transfer->has_discard_bit);
            } catch (const IoShutdownError& failure) {
                // The immutable map owner can differ from a direct invocation's
                // owner. Wake retained siblings before their cooperative join,
                // while the parent still protects every child's mutation geometry.
                // Publish the exception only after that width freeze has unwound.
                if (transfer->retry_context != nullptr)
                    transfer->retry_context->BeginFailure(failure.code().value());
                throw;
            }

            transfer->group_ns.fetch_add(stats.sort_ns, std::memory_order_relaxed);
            transfer->insert_ns.fetch_add(stats.insert_ns, std::memory_order_relaxed);
            transfer->fused_ns.fetch_add(stats.fused_ns, std::memory_order_relaxed);
            transfer->refresh_ns.fetch_add(stats.refresh_ns, std::memory_order_relaxed);
            transfer->remove_ns.fetch_add(stats.remove_ns, std::memory_order_relaxed);
            AccumulateInlineLockProfile(transfer->insert_locks, stats.insert_locks);
            AccumulateInlineLockProfile(transfer->fused_locks, stats.fused_locks);
            AccumulateInlineLockProfile(transfer->remove_locks, stats.remove_locks);
            transfer->output_routes.fetch_add(end - begin - stats.discarded_records,
                                              std::memory_order_relaxed);
            transfer->source_routes.fetch_add(stats.source_routes, std::memory_order_relaxed);
            transfer->inserted_routes.fetch_add(stats.inserted_routes, std::memory_order_relaxed);
            transfer->reused_routes.fetch_add(stats.reused_routes, std::memory_order_relaxed);
            transfer->refreshed_routes.fetch_add(stats.refreshed_routes, std::memory_order_relaxed);
            transfer->fused_routes.fetch_add(stats.fused_routes, std::memory_order_relaxed);
            transfer->removed_routes.fetch_add(stats.removed_routes, std::memory_order_relaxed);
            transfer->deferred_routes.fetch_add(stats.deferred_routes, std::memory_order_relaxed);
        };
        size_t lanes = work->stream_inner_plan.lanes;
        if (lanes > 1) {
            const unsigned prefix = std::min(
                transfer->map->MinChunkPrefixBitsWidthFrozen({transfer->output_value}, true),
                transfer->map->MinChunkPrefixBitsWidthFrozen(transfer->input_values, true));
            const unsigned bits = prefix > transfer->domain_bits
                ? std::min(8u, prefix - transfer->domain_bits) : 0u;
            lanes = std::min(lanes, size_t{1} << bits);
        }
        UpdateInlinePeak(transfer->stream_inner_max_lanes, lanes);
        if (lanes > work->stream_ordinary_inner_lanes)
            transfer->stream_inner_expanded_batches.fetch_add(
                1, std::memory_order_relaxed);
        if (lanes == 16)
            transfer->stream_inner_sixteen_batches.fetch_add(
                1, std::memory_order_relaxed);
        if (lanes == 1) {
            // An ordinary work item contains one high-hash domain. A producer
            // buffer transferred under journal pressure spans the whole hash
            // space and must not skip any radix bits while sorting its records.
            relocate_range(0, record_count,
                           work->whole_hash_space ? 0 : transfer->domain_bits);
        } else {
            unsigned child_bits = 0;
            while ((size_t{1} << child_bits) < lanes) ++child_bits;
            const auto partition_begin = std::chrono::steady_clock::now();
            const auto boundaries = detail::PartitionPublishedRecordsInPlace(
                record_hashes, record_masks, record_count, transfer->mask_bytes,
                transfer->domain_bits, child_bits);
            transfer->stream_inner_partition_ns.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - partition_begin).count()),
                std::memory_order_relaxed);
            transfer->stream_inner_batches.fetch_add(1, std::memory_order_relaxed);
            transfer->stream_inner_tasks.fetch_add(lanes, std::memory_order_relaxed);
            // The parent retains the shared buffer, gate credit, and width freeze
            // until every disjoint whole-chunk child has joined. Workers help run
            // children, so a pool full of parents cannot deadlock on its own queue.
            transfer->route_pipeline->RunCooperatively(lanes, [&](size_t ordinal) {
                relocate_range(boundaries[ordinal], boundaries[ordinal + 1],
                               transfer->domain_bits + child_bits);
            });
        }
    } catch (const IoShutdownError& failure) {
        // Every accepted child has joined before RunCooperatively throws, and
        // the width freeze above has now unwound. Admission takes route_mutex
        // before a width freeze, so error publication must never take the
        // reverse order. Keep journal/workspace ownership until publication.
        if (transfer->retry_context != nullptr) {
            transfer->retry_context->BeginFailure(failure.code().value());
            transfer->retry_context->NotifyForTesting(
                "compaction-inline-route-error-publication");
        }
        const auto error = std::current_exception();
        auto record_failure = [&] {
            if (!transfer->stream_error) {
                transfer->stream_error = error;
                transfer->stream_error_ready.store(true, std::memory_order_release);
            }
            transfer->journal_released.notify_all();
        };
        if (route_mutex_held_on_return) record_failure();
        else {
            std::lock_guard<std::mutex> lock(transfer->route_mutex);
            record_failure();
        }
        throw;
    }
}

// route_mutex must be held. A journal is already partitioned by hash. RAM is
// allocated only for admitted consumers, never divided among all pending shards.
static void SubmitStreamingReadyDomainsLocked(InlineRouteTransfer& transfer);

static bool SubmitStreamingDomainLocked(InlineRouteTransfer& transfer,
                                         size_t domain_index,
                                         bool opportunistic = false) {
    auto& domain = transfer.domains[domain_index];
    if (domain.active || transfer.stream_error) return false;
    auto& journal = *domain.stream_journal;
    const uint64_t ready = journal.readable_records();
    const bool final = transfer.drain_domains || transfer.stream_watermark == UINT64_MAX;
    const size_t capacity = detail::PlanStreamingRouteBatchRecords(
        ready, transfer.stream_capacity, journal.block_records(), final, opportunistic,
        &domain.stream_partial_target);
    if (capacity == 0) return false;
    auto published_frontier = [&transfer](size_t producer) {
        return transfer.stream_frontiers[producer].load(std::memory_order_acquire);
    };
    // Do not reserve a full buffer and dispatch merely because its first
    // block is ready. That creates undersized mutations and repeated packed
    // chunk rebuilds. A cached last-block header proves readiness of this
    // complete chosen target using cumulative per-producer requirements. A
    // spare-capacity admission may choose a substantial smaller target, but
    // must still publish ALL of it; it never executes a shortened mutation.
    if (!journal.BatchPublished(capacity, transfer.stream_frontiers.size(),
                                published_frontier)) return false;
    // Keep the successful header/read lease while admission is queued. Any
    // rejected gate or exception releases it; successful submission hands it
    // to the domain's sole consumer below.
    detail::StreamingRouteJournal::ReadBufferGuard read_lease(journal, false);
    const uint64_t raw_bytes = (capacity * (8u + transfer.mask_bytes) + 4095u) &
        ~uint64_t{4095};
    uint64_t scratch = raw_bytes + TRLMap::PublishedRelocationScratchUpperBound(
        capacity, transfer.mask_bytes, transfer.stable_reuse_possible, true);
    const uint64_t debt = RouteDestinationDebtUpperBound(
        capacity, transfer.stream_destination_bpe,
        transfer.stream_destination_chunks);
    const uint64_t available = transfer.transient_limit_bytes -
        transfer.stream_fixed_bytes - transfer.stream_active_bytes;
    if (scratch > UINT64_MAX - debt)
        throw std::overflow_error("streaming route admission overflows");
    // Inspecting every chunk in the shard is not free. A full gate can reject
    // this task from its known workspace/debt alone, before acquiring any TRL
    // locks. Completion is the event which can change this admission result.
    if (scratch + debt > available && transfer.stream_active != 0) return false;
    const auto bound_begin = std::chrono::steady_clock::now();
    uint64_t map_bytes =
        transfer.map->PublishedRelocationMapTransientUpperBound(
            transfer.domain_bits, domain_index, transfer.output_value,
            transfer.input_values);
    transfer.stream_bound_ns += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - bound_begin).count());
    ++transfer.stream_bound_calls;
    if (scratch > UINT64_MAX - debt || scratch + debt > UINT64_MAX - map_bytes)
        throw std::overflow_error("streaming route admission overflows");
    uint64_t extra = scratch + debt + map_bytes;
    if (extra > available) {
        if (transfer.stream_active != 0) return false;
        throw std::length_error("streaming route gate cannot fund one mutation");
    }
    auto work = std::make_shared<InlineRouteWork>();
    if (transfer.stream_inner_parallel_enabled) {
        const size_t workers = transfer.route_pipeline->worker_count();
        // Count complete targets without probing another journal header. An
        // unpublished target can overestimate runnable work and conservatively
        // suppress expansion, never authorize an early mutation. This domain
        // is already publication-checked above. Stop once eight-lane batches
        // would cover the pool; larger counts have the same policy result.
        const size_t covering_batches = workers / 8u + (workers % 8u != 0);
        size_t ready_batches = 1;
        for (size_t index = 0;
             index < transfer.domains.size() && ready_batches < covering_batches;
             ++index) {
            const auto& pending = transfer.domains[index];
            if (index == domain_index || pending.active) continue;
            const uint64_t records = pending.stream_journal->readable_records();
            if (records >= transfer.stream_capacity ||
                (records != 0 && (transfer.drain_domains ||
                                 transfer.stream_watermark == UINT64_MAX)))
                ++ready_batches;
        }
        // Keep V23's exact fundable slots, not just its older four-lane slots.
        // Only execution width changes: no new threads, target, or ready gate.
        work->stream_inner_plan = PlanElasticStreamingRouteInnerParallel(
            extra, available, map_bytes, capacity, transfer.mask_bytes,
            journal.block_records(), transfer.domain_bits,
            transfer.stream_mutation_prefix_bits, workers,
            transfer.stream_active, ready_batches,
            &work->stream_ordinary_inner_lanes);
        scratch += work->stream_inner_plan.scratch_extra_bytes;
        map_bytes += work->stream_inner_plan.map_extra_bytes;
        extra = scratch + debt + map_bytes;
        if (extra > available) std::abort();
    }
    transfer.route_pipeline->AccountRouteMemory(scratch, debt, map_bytes);
    transfer.stream_active_bytes += extra;
    ++transfer.stream_active;
    transfer.stream_active_lanes += work->stream_inner_plan.lanes;
    transfer.stream_peak_active = std::max(transfer.stream_peak_active, transfer.stream_active);
    UpdateInlinePeak(transfer.peak_total_route_bytes,
        transfer.stream_fixed_bytes + transfer.stream_active_bytes);
    try {
        work->stream_mapping_bytes = raw_bytes;
        work->stream_mapping = ::mmap(nullptr, raw_bytes, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (work->stream_mapping == MAP_FAILED) throw std::bad_alloc();
        work->stream_hashes = static_cast<uint64_t*>(work->stream_mapping);
        work->stream_masks = reinterpret_cast<uint8_t*>(work->stream_hashes + capacity);
        domain.active = true;
        transfer.route_pipeline->Submit(transfer.route_batch,
            [&transfer, work, domain_index, scratch, debt, map_bytes, extra,
             capacity, raw_bytes] {
                std::exception_ptr error;
                bool terminal_failure = false;
                try {
                    // The active domain owns its read buffer. Direct reads
                    // neither hold the admission mutex nor block appending to
                    // this or any other shard's independent write buffer.
                    auto& input = *transfer.domains[domain_index].stream_journal;
                    detail::StreamingRouteJournal::ReadBufferGuard read_cleanup(input);
                    auto frontier = [&transfer](size_t producer) {
                        return transfer.stream_frontiers[producer].load(
                            std::memory_order_acquire);
                    };
                    const auto fill_begin = std::chrono::steady_clock::now();
                    const auto extent = input.BeginPublishedBatch(
                        capacity, transfer.stream_frontiers.size(), frontier);
                    if (!extent)
                        throw std::logic_error("admitted streaming batch lost publication");
                    static_assert(detail::kStreamingRouteReadBlockBytes ==
                                  detail::StreamingRouteJournal::kBlockBytes);
                    // The raw SoA remains live. Only the scratch reserved for
                    // the later mutation may fund these temporary readers;
                    // never borrow destination debt or map-overlap credits.
                    const auto filled = detail::ReadStreamingRouteBatch(
                        capacity, input.block_records(), transfer.mask_bytes,
                        scratch - raw_bytes, transfer.stream_inner_parallel_enabled,
                        input.BatchReadBuffer(), work->stream_hashes, work->stream_masks,
                        [&](size_t block, uint8_t* buffer) {
                            const auto read = input.ReadPublishedBatchBlock(
                                *extent, block, buffer, transfer.stream_frontiers.size(), frontier);
                            return detail::StreamingRouteBatchBlock{
                                read.records, read.count, read.ahead_of_global_minimum,
                                read.physical_read_bytes};
                        },
                        [&](size_t lanes, const auto& child) {
                            transfer.route_pipeline->RunCooperatively(lanes, child);
                        }, PhaseTrace::Enabled());
                    // Every child has joined and freed its owned read buffer.
                    // Failure leaves the whole cursor unchanged and never
                    // reaches mutation; success consumes exactly this extent.
                    input.CommitPublishedBatch(*extent);
                    work->stream_count = filled.records;
                    transfer.stream_early_blocks.fetch_add(filled.early_blocks, std::memory_order_relaxed);
                    transfer.stream_early_records.fetch_add(filled.early_records, std::memory_order_relaxed);
                    transfer.stream_fill_read_ns.fetch_add(filled.read_elapsed_ns, std::memory_order_relaxed);
                    transfer.stream_fill_transpose_ns.fetch_add(filled.transpose_elapsed_ns, std::memory_order_relaxed);
                    transfer.stream_fill_disk_bytes.fetch_add(filled.physical_read_bytes, std::memory_order_relaxed);
                    if (filled.lanes > 1)
                        transfer.stream_parallel_fill_batches.fetch_add(1, std::memory_order_relaxed);
                    UpdateInlinePeak(transfer.stream_fill_max_lanes, filled.lanes);
                    UpdateInlinePeak(transfer.stream_fill_scratch_peak, filled.scratch_bytes);
                    transfer.stream_fill_ns.fetch_add(static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - fill_begin).count()),
                        std::memory_order_relaxed);
                    // Admission proved this entire physical-block-aligned
                    // target ready. A short mutation would silently recreate
                    // the repeated-rebuild regression this gate prevents.
                    if (work->stream_count != capacity) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                            axiom::DiagnosticPrintf(log,
                                "[tiering] FATAL: admitted streaming batch shortened "
                                "expected=%zu actual=%zu\n", capacity, work->stream_count);
                        });
                        std::abort();
                    }
                    if (transfer.stream_producers_finished.load(
                            std::memory_order_acquire) < transfer.parts.size())
                        transfer.stream_overlapped_tasks.fetch_add(1, std::memory_order_relaxed);
                    ExecuteInlineRouteWork(&transfer, work);
                    if (current_io_retry_context != nullptr &&
                        transfer.stream_producers_finished.load(std::memory_order_acquire) < transfer.parts.size())
                        current_io_retry_context->NotifyForTesting("compaction-stream-routes-applied-with-active-producers");
                    if (const char* crash = std::getenv("AXIOM_CRASH_AFTER_STREAM_ROUTE_BATCH")) {
                        if (std::strcmp(crash, "1") == 0 &&
                            transfer.stream_producers_finished.load(
                                std::memory_order_acquire) < transfer.parts.size())
                            ::_exit(87);
                    }
                } catch (const IoShutdownError& failure) {
                    if (transfer.retry_context != nullptr)
                        transfer.retry_context->BeginFailure(failure.code().value());
                    terminal_failure = true;
                    error = std::current_exception();
                } catch (...) { error = std::current_exception(); }
                // Free the actual allocation BEFORE returning its memory credit.
                work->ReleaseStreamingBuffer();
                std::lock_guard<std::mutex> lock(transfer.route_mutex);
                transfer.domains[domain_index].active = false;
                --transfer.stream_active;
                if (transfer.stream_active_lanes < work->stream_inner_plan.lanes)
                    std::abort();
                transfer.stream_active_lanes -= work->stream_inner_plan.lanes;
                transfer.stream_active_bytes -= extra;
                // A typed terminal failure can follow published chunks. All
                // child buffers/overlap have joined and freed, but the full
                // admitted destination debt remains conservatively charged
                // until RetireTerminalRouting physically destroys the map.
                transfer.route_pipeline->ReleaseRouteMemory(
                    scratch, terminal_failure ? 0 : debt, map_bytes);
                if (error && !transfer.stream_error) {
                    transfer.stream_error = error;
                    transfer.stream_error_ready.store(true, std::memory_order_release);
                }
                try {
                    // Enqueue successors before this item completes, preserving
                    // the batch's outstanding count across domain generations.
                    SubmitStreamingReadyDomainsLocked(transfer);
                } catch (...) {
                    if (!transfer.stream_error) {
                        transfer.stream_error = std::current_exception();
                        transfer.stream_error_ready.store(true, std::memory_order_release);
                    }
                }
                transfer.journal_released.notify_all();
            });
    } catch (...) {
        work->ReleaseStreamingBuffer();
        transfer.stream_active_bytes -= extra;
        --transfer.stream_active;
        transfer.stream_active_lanes -= work->stream_inner_plan.lanes;
        transfer.route_pipeline->ReleaseRouteMemory(scratch, debt, map_bytes);
        domain.active = false;
        throw;
    }
    read_lease.Keep();
    transfer.tasks.fetch_add(1, std::memory_order_relaxed);
    domain.stream_partial_target = 0;
    if (opportunistic && !final && capacity < transfer.stream_capacity) {
        ++transfer.stream_partial_tasks;
        transfer.stream_partial_records += capacity;
    }
    return true;
}

// Full targets get the first chance at the unchanged byte gate. Only then may
// substantial partial targets occupy otherwise uncovered worker capacity. This
// runs on frontier publication and task completion, not on every appended key
// or disk block. No active journal is inspected: its reader cache has one owner.
static void SubmitStreamingReadyDomainsLocked(InlineRouteTransfer& transfer) {
    for (size_t i = 0; i < transfer.domains.size(); ++i)
        (void)SubmitStreamingDomainLocked(transfer, i);
    if (transfer.drain_domains || transfer.stream_watermark == UINT64_MAX ||
        transfer.stream_error) return;
    const size_t workers = transfer.route_pipeline->worker_count();
    const size_t start = transfer.stream_partial_cursor;
    for (size_t step = 0; step < transfer.domains.size(); ++step) {
        if (transfer.stream_active_lanes >= workers ||
            transfer.route_pipeline->pending_tasks() >= workers) break;
        const size_t i = (start + step) % transfer.domains.size();
        const auto& domain = transfer.domains[i];
        if (domain.active || domain.stream_journal->readable_records() >=
                                 transfer.stream_capacity) continue;
        if (SubmitStreamingDomainLocked(transfer, i, true))
            transfer.stream_partial_cursor = (i + 1u) % transfer.domains.size();
    }
}

static void ScatterStreamingProducerBlock(InlineRouteTransfer& transfer,
                                           size_t producer, uint8_t* records,
                                           size_t count) {
    const auto scatter_begin = std::chrono::steady_clock::now();
    uint64_t wait_ns = 0;
    const auto boundaries = detail::PartitionStreamingProducerRecords(
        records, count, transfer.mask_bytes, transfer.domain_bits);
    // Partial try-appends need independent starts: boundaries[index] is also
    // the preceding domain's end. This 512-byte array fits the existing 4 KiB
    // producer control allowance; the partition helper's count/cursor tables
    // are already dead before traversal, and no record staging is added.
    std::array<uint16_t, 256> cursors{};
    std::copy_n(boundaries.begin(), transfer.domains.size(), cursors.begin());
    const auto& first_journal = *transfer.domains.front().stream_journal;
    const size_t target_blocks = transfer.stream_capacity / first_journal.block_records();
    const size_t minimum_records = (target_blocks / 2u + target_blocks % 2u) *
        first_journal.block_records();
    detail::VisitStreamingDomainsReadyFirst(transfer.domains.size(), producer,
        [&](size_t index, bool blocking) {
        if (cursors[index] == boundaries[index + 1]) return true;
        const auto wait_begin = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> append_lock(
            *transfer.domains[index].stream_append_mutex, std::defer_lock);
        if (blocking) append_lock.lock();
        else if (!append_lock.try_lock()) return false;
        wait_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - wait_begin).count());
        auto& journal = *transfer.domains[index].stream_journal;
        const uint64_t before = journal.written_bytes();
        const size_t consumed = journal.AppendProducerRecordsAvailable(
            records + cursors[index] * (16u + transfer.mask_bytes),
            boundaries[index + 1] - cursors[index], producer, minimum_records,
            append_lock, blocking);
        cursors[index] += static_cast<uint16_t>(consumed);
        const bool complete = cursors[index] == boundaries[index + 1];
        const bool sealed = journal.written_bytes() != before;
        // Never acquire the admission mutex while holding an append mutex.
        append_lock.unlock();
        // This producer has not published completion, so only full targets
        // are eligible here. An underfull journal needs no admission lock;
        // the appender that seals enough records still triggers the normal
        // locked check, as do unchanged frontier/completion notifications.
        if (sealed && journal.readable_records() >= transfer.stream_capacity) {
            std::lock_guard<std::mutex> lock(transfer.route_mutex);
            (void)SubmitStreamingDomainLocked(transfer, index);
        }
        return complete;
    });
    const uint64_t elapsed = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - scatter_begin).count());
    transfer.stream_scatter_wait_ns.fetch_add(wait_ns, std::memory_order_relaxed);
    transfer.stream_scatter_ns.fetch_add(elapsed - wait_ns, std::memory_order_relaxed);
    if (transfer.stream_error_ready.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(transfer.route_mutex);
        std::rethrow_exception(transfer.stream_error);
    }
}

static void PublishStreamingFrontier(InlineRouteTransfer& transfer, size_t producer,
                                      uint64_t relative_end, bool finished) {
    std::lock_guard<std::mutex> lock(transfer.route_mutex);
    if (transfer.stream_error) std::rethrow_exception(transfer.stream_error);
    if (producer >= transfer.stream_frontiers.size() ||
        relative_end < transfer.stream_frontiers[producer].load(std::memory_order_relaxed))
        std::abort();
    transfer.stream_frontiers[producer].store(
        finished ? UINT64_MAX : relative_end, std::memory_order_release);
    if (finished) transfer.stream_producers_finished.fetch_add(1, std::memory_order_release);
    transfer.stream_watermark = UINT64_MAX;
    for (const auto& frontier : transfer.stream_frontiers)
        transfer.stream_watermark = std::min(transfer.stream_watermark,
            frontier.load(std::memory_order_relaxed));
    if (transfer.stream_watermark == UINT64_MAX)
        for (auto& domain : transfer.domains) {
            std::lock_guard<std::mutex> append_lock(*domain.stream_append_mutex);
            const uint64_t before = domain.stream_journal->written_bytes();
            // Every producer has flushed and published completion. Reuse the
            // now-immutable write block for the final handoff; earlier blocks
            // remain on disk and admission still requires the complete batch.
            domain.stream_journal->Finish();
            transfer.stream_ram_tail_blocks +=
                (domain.stream_journal->written_bytes() - before) /
                detail::StreamingRouteJournal::kBlockBytes;
        }
    SubmitStreamingReadyDomainsLocked(transfer);
}

static void InitializeStreamingStorage(InlineRouteTransfer& transfer,
                                       size_t producers, size_t active_producers,
                                       uint64_t extra_per_producer,
                                       const StreamingRouteDomainPlan& plan,
                                       const std::string& directory) {
    using Journal = detail::StreamingRouteJournal;
    const uint64_t domains = transfer.domains.size();
    transfer.stream_fixed_bytes = StreamingRouteFixedBytes(
        producers, active_producers, domains, extra_per_producer);
    if (plan.domain_count != domains || plan.fixed_bytes != transfer.stream_fixed_bytes ||
        plan.records_per_buffer == 0)
        throw std::logic_error("streaming domain plan changed before allocation");
    transfer.route_pipeline->AccountRouteMemory(transfer.stream_fixed_bytes, 0, 0);
    const uint64_t limit = transfer.transient_limit_bytes;
    if (transfer.stream_fixed_bytes >= limit)
        throw std::length_error("streaming gate cannot fund producer storage");
    static_assert(sizeof(std::atomic<uint64_t>) == sizeof(uint64_t),
                  "producer frontier words must preserve the existing allowance");
    transfer.stream_frontiers = std::vector<std::atomic<uint64_t>>(producers);
    for (auto& frontier : transfer.stream_frontiers)
        frontier.store(0, std::memory_order_relaxed);
    for (size_t i = 0; i < domains; ++i) {
        transfer.domains[i].stream_append_mutex = std::make_unique<std::mutex>();
        transfer.domains[i].stream_journal = std::make_unique<Journal>(
            directory + "/" + transfer.output_bucket_id + "-bottom-epoch-stream-shard-" +
                std::to_string(i) + ".route", transfer.mask_bytes,
            transfer.route_pipeline, false, producers);
    }
    const uint64_t block_records = transfer.domains.front().stream_journal->block_records();
    transfer.stream_capacity = plan.records_per_buffer;
    if (transfer.stream_capacity % block_records != 0)
        throw std::logic_error("streaming domain plan split a journal block");
    UpdateInlinePeak(transfer.peak_total_route_bytes, transfer.stream_fixed_bytes);
    axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
        log << "[tiering] streaming-route-plan out=" << transfer.output_bucket_id
                  << " producers=" << producers << " domains=" << domains
                  << " active-producers=" << active_producers
                  << " extra-control-per-producer=" << extra_per_producer
                  << " records-per-buffer=" << transfer.stream_capacity
                  << " fixed-bytes=" << transfer.stream_fixed_bytes
                  << " projected-buffers=" << plan.projected_buffers
                  << " projected-inner-lanes=" << plan.inner_lanes
                  << " projected-map-headroom=" << plan.map_headroom_bytes
                  << " memory-limit=" << limit
                  << " scratch-io=direct mode=hash-spool frontier=per-producer\n";
    });
}

// route_mutex must be held. Moving a domain into a work item preserves its
// accounted capacity exactly; completion releases it after the vectors free.
static bool SubmitInlineDomainLocked(InlineRouteTransfer& transfer,
                                     size_t domain_index) {
    if (transfer.stream_error) return false;
    if (transfer.streaming)
        return SubmitStreamingDomainLocked(transfer, domain_index);
    auto& domain = transfer.domains[domain_index];
    if (domain.hashes.empty() ||
        (transfer.route_pipeline != nullptr && domain.active)) {
        return false;
    }
    auto work = std::make_shared<InlineRouteWork>();
    work->owned_bytes = InlineDomainBytes(domain);
    work->hashes = std::move(domain.hashes);
    work->masks = std::move(domain.masks);
    std::vector<uint64_t>{}.swap(domain.hashes);
    std::vector<uint8_t>{}.swap(domain.masks);
    transfer.tasks.fetch_add(1, std::memory_order_relaxed);
    if (transfer.route_pipeline != nullptr) {
        domain.active = true;
        try {
            transfer.route_pipeline->Submit(
                transfer.route_batch,
                [&transfer, work, domain_index] {
                    try {
                        ExecuteInlineRouteWork(&transfer, work);
                    } catch (...) {
                        std::lock_guard<std::mutex> lock(
                            transfer.route_mutex);
                        auto& failed_domain = transfer.domains[domain_index];
                        FinishInlineDomainPredecessorWaitLocked(
                            transfer, failed_domain);
                        failed_domain.active = false;
                        transfer.journal_released.notify_all();
                        throw;
                    }

                    // Submit the successor BEFORE this task returns. The
                    // route pipeline increments the shared batch's outstanding
                    // count before completing the current item, so Wait cannot
                    // observe a false zero between a domain generation and its
                    // accumulated successor.
                    std::lock_guard<std::mutex> lock(transfer.route_mutex);
                    auto& completed_domain = transfer.domains[domain_index];
                    if (!completed_domain.active) std::abort();
                    FinishInlineDomainPredecessorWaitLocked(
                        transfer, completed_domain);
                    completed_domain.active = false;
                    if (!completed_domain.hashes.empty() &&
                        (transfer.drain_domains ||
                         InlineDomainBytes(completed_domain) >=
                             transfer.task_target_bytes)) {
                        (void)SubmitInlineDomainLocked(transfer,
                                                       domain_index);
                    }
                    transfer.journal_released.notify_all();
                });
        } catch (...) {
            // Failed admission owns no queued task, so it must release the
            // moved journal buffers itself before the merge error propagates.
            domain.active = false;
            ReleaseInlineRouteWork(&transfer, work, true);
            throw;
        }
    } else {
        ExecuteInlineRouteWork(&transfer, work, true);
    }
    return true;
}

// route_mutex must be held. Pressure flushes the largest partial domain, so
// the fixed journal cap cannot deadlock behind a batch target.
static bool SubmitLargestInlineDomainLocked(InlineRouteTransfer& transfer) {
    size_t largest = transfer.domains.size();
    uint64_t largest_bytes = 0;
    for (size_t i = 0; i < transfer.domains.size(); ++i) {
        const uint64_t bytes = InlineDomainBytes(transfer.domains[i]);
        if (!transfer.domains[i].hashes.empty() &&
            (transfer.route_pipeline == nullptr ||
             !transfer.domains[i].active) &&
            bytes > largest_bytes) {
            largest = i;
            largest_bytes = bytes;
        }
    }
    return largest != transfer.domains.size() &&
           SubmitInlineDomainLocked(transfer, largest);
}

static void WaitForInlineJournalBudgetLocked(
    InlineRouteTransfer& transfer, std::unique_lock<std::mutex>& lock,
    uint64_t additional_bytes) {
    const auto wait_begin = std::chrono::steady_clock::now();
    bool waited = false;
    while (transfer.journal_bytes.load(std::memory_order_relaxed) +
               additional_bytes > transfer.journal_limit_bytes) {
        if (transfer.stream_error) std::rethrow_exception(transfer.stream_error);
        // A partial aggregate below its normal task target must still become
        // executable under pressure; otherwise producers and the bounded
        // journal could wait on one another forever.
        (void)SubmitLargestInlineDomainLocked(transfer);
        if (transfer.journal_bytes.load(std::memory_order_relaxed) +
                additional_bytes <= transfer.journal_limit_bytes)
            break;
        waited = true;
        transfer.journal_waiters.fetch_add(1, std::memory_order_release);
        if (transfer.journal_bytes.load(std::memory_order_relaxed) +
                additional_bytes > transfer.journal_limit_bytes) {
            transfer.journal_released.wait(lock);
        }
        const uint64_t prior_waiters = transfer.journal_waiters.fetch_sub(
            1, std::memory_order_acq_rel);
        if (prior_waiters == 0) std::abort();
    }
    if (waited) {
        transfer.backpressure_ns.fetch_add(
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_begin).count()),
            std::memory_order_relaxed);
    }
}

static void ScatterInlineSlices(
    InlineRouteTransfer& transfer,
    std::vector<InlineRouteSlice>& slices, size_t eligible) {
    if (eligible == 0) return;
    const size_t domain_count = transfer.domains.size();
    std::vector<size_t> counts(domain_count, 0);
    for (size_t i = 0; i < eligible; ++i) {
        for (uint64_t hash : slices[i].hashes) {
            const size_t domain = transfer.domain_bits == 0
                ? 0 : static_cast<size_t>(hash >> (64 - transfer.domain_bits));
            ++counts[domain];
        }
    }

    std::unique_lock<std::mutex> lock(transfer.route_mutex);
    if (transfer.stream_error) std::rethrow_exception(transfer.stream_error);
    uint64_t additional = 0;
    for (size_t domain = 0; domain < domain_count; ++domain) {
        auto& pending = transfer.domains[domain];
        const size_t hash_need = pending.hashes.size() + counts[domain];
        const size_t mask_need = pending.masks.size() +
                                 counts[domain] * transfer.mask_bytes;
        if (hash_need > pending.hashes.capacity())
            additional += (hash_need - pending.hashes.capacity()) *
                          sizeof(uint64_t);
        if (mask_need > pending.masks.capacity())
            additional += (mask_need - pending.masks.capacity()) *
                          sizeof(uint8_t);
    }
    const uint64_t live = transfer.journal_bytes.load(std::memory_order_relaxed);
    if (live > transfer.journal_limit_bytes) std::abort();
    if (additional > transfer.journal_limit_bytes - live) {
        // Producers may own the entire journal allowance. Waiting for space
        // to copy their records into domain buffers would leave consumers
        // with nothing to execute and therefore nothing they could release.
        // Transfer these existing allocations directly to the route batch.
        // Domain consolidation is an optimization; per-chunk TRL locks are
        // the mutation ownership boundary, including for overlapping tasks.
        // The original charge remains live until the consumer frees it.
        if (transfer.route_pipeline != nullptr) lock.unlock();
        for (size_t i = 0; i < eligible; ++i) {
            auto& slice = slices[i];
            auto work = std::make_shared<InlineRouteWork>();
            work->owned_bytes = slice.hashes.capacity() * sizeof(uint64_t) +
                                slice.masks.capacity();
            work->hashes = std::move(slice.hashes);
            work->masks = std::move(slice.masks);
            work->whole_hash_space = true;
            transfer.tasks.fetch_add(1, std::memory_order_relaxed);
            if (transfer.route_pipeline != nullptr) {
                try {
                    std::lock_guard<std::mutex> admission(transfer.route_mutex);
                    if (transfer.stream_error)
                        std::rethrow_exception(transfer.stream_error);
                    transfer.route_pipeline->Submit(transfer.route_batch,
                        [&transfer, work] { ExecuteInlineRouteWork(&transfer, work); });
                } catch (...) {
                    ReleaseInlineRouteWork(&transfer, work);
                    throw;
                }
            } else {
                // Direct callers retain their existing single mutation
                // lane and its fixed workspace reservation.
                ExecuteInlineRouteWork(&transfer, work, true);
            }
        }
        return;
    }

    uint64_t capacity_before = 0;
    for (const auto& domain : transfer.domains)
        capacity_before += InlineDomainBytes(domain);
    for (size_t domain = 0; domain < domain_count; ++domain) {
        auto& pending = transfer.domains[domain];
        pending.hashes.reserve(pending.hashes.size() + counts[domain]);
        pending.masks.reserve(pending.masks.size() +
                              counts[domain] * transfer.mask_bytes);
    }
    uint64_t capacity_after = 0;
    for (const auto& domain : transfer.domains)
        capacity_after += InlineDomainBytes(domain);
    if (capacity_after < capacity_before) std::abort();
    const uint64_t added = capacity_after - capacity_before;
    transfer.journal_bytes.fetch_add(added, std::memory_order_relaxed);
    AccountInlineRouteScratch(&transfer, added);
    UpdateInlinePeak(transfer.peak_journal_bytes,
                     transfer.journal_bytes.load(std::memory_order_relaxed));
    UpdateInlinePeak(transfer.peak_total_route_bytes,
                     transfer.journal_bytes.load(std::memory_order_relaxed));

    uint64_t released = 0;
    for (size_t i = 0; i < eligible; ++i) {
        InlineRouteSlice& slice = slices[i];
        for (size_t hash_index = 0; hash_index < slice.hashes.size(); ++hash_index) {
            const uint64_t hash = slice.hashes[hash_index];
            const size_t domain = transfer.domain_bits == 0
                ? 0 : static_cast<size_t>(hash >> (64 - transfer.domain_bits));
            auto& pending = transfer.domains[domain];
            if (pending.active && pending.hashes.empty() &&
                !pending.blocked_by_active) {
                pending.blocked_by_active = true;
                pending.blocked_since = std::chrono::steady_clock::now();
            }
            pending.hashes.push_back(hash);
            const size_t mask_base = hash_index * transfer.mask_bytes;
            pending.masks.insert(
                pending.masks.end(),
                slice.masks.begin() + static_cast<ptrdiff_t>(mask_base),
                slice.masks.begin() + static_cast<ptrdiff_t>(
                    mask_base + transfer.mask_bytes));
        }
        released += slice.hashes.capacity() * sizeof(uint64_t) +
                    slice.masks.capacity() * sizeof(uint8_t);
        std::vector<uint64_t>{}.swap(slice.hashes);
        std::vector<uint8_t>{}.swap(slice.masks);
    }
    const uint64_t prior = transfer.journal_bytes.fetch_sub(
        released, std::memory_order_relaxed);
    if (prior < released) std::abort();
    ReleaseInlineRouteScratch(&transfer, released);

    for (size_t domain = 0; domain < domain_count; ++domain) {
        if (InlineDomainBytes(transfer.domains[domain]) >=
            transfer.task_target_bytes)
            (void)SubmitInlineDomainLocked(transfer, domain);
    }
    lock.unlock();
    if (released != 0) transfer.journal_released.notify_all();
}

static void FlushAndWaitInlineRoutes(InlineRouteTransfer& transfer) {
    const auto drain_begin = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> lock(transfer.route_mutex);
        transfer.drain_start_bytes =
            transfer.journal_bytes.load(std::memory_order_relaxed);
        for (const auto& domain : transfer.domains) {
            transfer.drain_start_domains +=
                domain.active || !domain.hashes.empty() ||
                (domain.stream_journal && domain.stream_journal->pending_records() != 0);
            if (transfer.streaming)
                transfer.drain_start_bytes +=
                    domain.stream_journal->pending_records() *
                    (8u + transfer.mask_bytes);
        }
        transfer.drain_domains = true;
        for (size_t domain = 0; domain < transfer.domains.size(); ++domain)
            (void)SubmitInlineDomainLocked(transfer, domain);
    }
    if (transfer.route_pipeline != nullptr) {
        transfer.route_pipeline->Wait(transfer.route_batch);
        std::lock_guard<std::mutex> lock(transfer.route_mutex);
        if (transfer.stream_error) std::rethrow_exception(transfer.stream_error);
        for (const auto& domain : transfer.domains) {
            if (domain.active || !domain.hashes.empty() ||
                (domain.stream_journal && domain.stream_journal->pending_records() != 0))
                std::abort();
        }
    }
    transfer.drain_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - drain_begin).count());
}

// Build one self-consistent metadata image from the sealed prefix of every
// range partition.  Page indices are rebased from each partition's private id
// block to its current position in the union; replacing this whole object
// under the database metadata lock makes changes in those positions invisible
// to readers.
static BucketMetadata BuildInlineRouteSnapshot(InlineRouteTransfer& transfer) {
    BucketMetadata metadata;
    metadata.bucket_id = transfer.output_bucket_id;
    // Metadata names the physical output run. This differs from output_value
    // for the stable bottom, whose successive physical generations all share
    // one logical TRL route identity.
    metadata.bucket_number = transfer.output_bucket_number;
    metadata.file_number = transfer.output_file_number;
    metadata.pending_compaction_max_seq = transfer.output_max_seq;
    metadata.record_format = transfer.record_format;
    metadata.page_format = kChecksummedPageFormat;
    metadata.checksum_kind = kXxh3PageChecksum;
    metadata.record_base_seq = transfer.record_base_seq;
    metadata.record_max_seq = transfer.output_max_seq;
    metadata.point_max_seq = 0;
    metadata.range_tombstones = transfer.range_tombstones;
    metadata.prefix_length = 2;

    std::vector<size_t> live;
    live.reserve(transfer.parts.size());
    size_t chunks = 0, separators = 0, sstables = 0, bitmap_bytes = 0;
    for (size_t i = 0; i < transfer.parts.size(); ++i) {
        const auto& part = transfer.parts[i];
        if (!part.any) continue;
        metadata.has_point_deletions |= part.has_point_deletions;
        metadata.has_multi_versions |= part.has_multi_versions;
        metadata.has_merge_operands |= part.has_merge_operands;
        metadata.point_max_seq = std::max(metadata.point_max_seq, part.point_max_seq);
        if (!live.empty()) {
            if (chunks != 0 && !part.chunks.empty()) ++separators;
            bitmap_bytes = sstables * (BucketMetadata::PAGES_PER_SSTABLE / 8);
        }
        chunks += part.chunks.size();
        separators += part.separators.size();
        sstables += part.sstable_ids.size();
        bitmap_bytes += part.valid_pages.size();
        live.push_back(i);
    }
    // The immutable union is rebuilt at every sealed frontier. Allocate each
    // union array once, avoiding geometric growth/copies during publication.
    // The last live partition keeps its actual bitmap length; only preceding
    // partitions are padded to their physical SST slot boundary below.
    metadata.published_key_ranges.reserve(live.size());
    metadata.chunks.reserve(chunks);
    metadata.chunk_separators.reserve(separators);
    metadata.sstable_ids.reserve(sstables);
    metadata.valid_pages_bitmap.reserve(bitmap_bytes);

    uint64_t base_slot = 0;
    const std::vector<uint8_t>* previous_last = nullptr;
    for (size_t ordinal = 0; ordinal < live.size(); ++ordinal) {
        const auto& part = transfer.parts[live[ordinal]];
        metadata.published_key_ranges.emplace_back(part.first_key, part.last_key);
        const uint64_t delta_pages =
            (part.sstable_ids.front() - base_slot) * 16384ULL;
        for (const ChunkEntry& chunk : part.chunks) {
            ChunkEntry rebased = chunk;
            rebased.start_page_index -= delta_pages;
            rebased.end_page_index -= delta_pages;
            if (rebased.readable_end_page_index != 0)
                rebased.readable_end_page_index -= delta_pages;
            metadata.chunks.push_back(std::move(rebased));
        }
        if (previous_last != nullptr && !part.chunks.empty()) {
            size_t different = 0;
            const size_t common = std::min(part.first_key.size(),
                                           previous_last->size());
            while (different < common &&
                   part.first_key[different] == (*previous_last)[different])
                ++different;
            metadata.chunk_separators.emplace_back(
                part.first_key.begin(),
                part.first_key.begin() + static_cast<ptrdiff_t>(
                    std::min(different + 1, part.first_key.size())));
        }
        metadata.chunk_separators.insert(metadata.chunk_separators.end(),
                                         part.separators.begin(),
                                         part.separators.end());
        metadata.valid_pages_bitmap.insert(metadata.valid_pages_bitmap.end(),
                                           part.valid_pages.begin(),
                                           part.valid_pages.end());
        if (ordinal + 1 < live.size()) {
            metadata.valid_pages_bitmap.resize(
                static_cast<size_t>(base_slot + part.sstable_ids.size()) *
                    (BucketMetadata::PAGES_PER_SSTABLE / 8),
                0);
        }
        base_slot += part.sstable_ids.size();
        metadata.sstable_ids.insert(metadata.sstable_ids.end(),
                                    part.sstable_ids.begin(),
                                    part.sstable_ids.end());
        if (!part.chunks.empty()) previous_last = &part.last_key;
    }
    return metadata;
}

// ── EAGER SUPERSESSION (docs/eager_supersede_design.md, rev 3) ──────────────
// Remove old-generation routes behind the merge's SEAL frontier instead of
// holding two full generations of entry buffers until commit. Ordering law:
// seal (fsync+close) -> publish (in-memory metadata union snapshot) ->
// remove (old routes for batches wholly behind the frontier). Truncated
// fingerprints make this unsafe for the authoritative transfer path: members
// of one hash alias class are unrelated in key order, so a frontier removal
// can consume a future member. Kept only for non-transfer diagnostics; runtime
// .trl replay and algorithm recovery are forbidden.
// bottom fold retains almost a complete old generation while building the
// replacement (measured 216M excess routes at 200M live keys). This is the
// only compaction route-transfer algorithm, not an optional optimization.

static size_t EagerSupersedeSstQuantum() {
    static const size_t quantum = [] {
        const char* e = std::getenv("AXIOM_EAGER_SST_QUANTUM");
        if (e != nullptr) {
            const long v = std::strtol(e, nullptr, 10);
            if (v > 0) return static_cast<size_t>(v);
        }
        // Two durable SSTs amortize the dense route-table work without the
        // q1 table churn seen at 100M. Packed provenance makes this q2 bound
        // smaller than the former q1 representation (9B/key versus 16B/key).
        return size_t{2};
    }();
    return quantum;
}

// Durable physical retirement deliberately has a coarser cadence than route
// maintenance. Rewriting a growing run-metadata image every two 64MiB SSTs is
// quadratic metadata traffic at large scale; 16 SSTs is a 1GiB recovery unit,
// matching the fragment scale used by incremental-compaction systems while
// bounding worst-case source-retirement lag independently of item count.
static size_t DurableFragmentSstQuantum() {
    static const size_t quantum = [] {
        const char* e = std::getenv("AXIOM_DURABLE_FRAGMENT_SST_QUANTUM");
        if (e != nullptr) {
            const long v = std::strtol(e, nullptr, 10);
            if (v > 0) return static_cast<size_t>(v);
        }
        return size_t{16};
    }();
    return quantum;
}

// Cross-partition state for mid-merge metadata snapshots. Chunk page indices
// live in each partition's ID space until commit rebases them, and partition
// p's final slot base depends on every earlier partition's FINAL sstable
// count -- unknowable mid-merge. So every seal RECOMPUTES the full union with
// the partitions' CURRENT counts as bases: each published snapshot is
// internally consistent at its instant (fences map a page to a POSITION in
// the snapshot's own sstable_ids list), and publish replaces the whole
// object atomically, so positions shifting between snapshots is invisible to
// readers. A snapshot only ever covers SEALED sstables; keys ahead of the
// frontier keep their old routes, so a probe against a snapshot that lacks
// them degrades to the ordinary wasted-probe path, never a wrong result.
struct SealShared {
    uint64_t file_number = 0;
    uint32_t record_format = kLegacyRecordFormat;
    uint64_t record_base_seq = 0;
    uint64_t record_max_seq = 0;
    RangeTombstoneImage::Ptr range_tombstones;
    std::mutex mu;
    struct PerPart {
        BucketMetadataVector<ChunkEntry> chunks;     // partition-ID space, sealed only
        BucketMetadataVector<BucketMetadataBytes> seps; // in-stream separators, sealed only
        BucketMetadataVector<uint64_t> sstable_ids;  // sealed sstables, id order
        BucketMetadataBytes valid_pages;             // sealed pages' bitmap bytes
        std::vector<uint8_t> first_key, last_key;    // for boundary separators
        bool any = false;
        uint32_t has_point_deletions = 0;
        uint32_t has_multi_versions = 0;
        uint32_t has_merge_operands = 0;
        uint64_t point_max_seq = 0;
    };
    std::vector<PerPart> parts;                       // indexed by partition ordinal
    std::string output_bucket_id;
    uint16_t output_bucket_number = 0;
};

// Build the union snapshot from every partition's SEALED content. Caller
// holds ss.mu. Replicates the commit-time assembly (rebase to current-count
// slot bases, partition-boundary separators, and short-partition padding) for
// the sealed prefix only. Each snapshot is internally consistent at its
// instant; page->position mappings may shift between snapshots, which is
// invisible because publish replaces the whole object atomically.
static BucketMetadata BuildSealSnapshot(SealShared& ss) {
    BucketMetadata m;
    m.bucket_id = ss.output_bucket_id;
    m.bucket_number = ss.output_bucket_number;
    m.file_number = ss.file_number;
    m.record_format = ss.record_format;
    m.page_format = kChecksummedPageFormat;
    m.checksum_kind = kXxh3PageChecksum;
    m.record_base_seq = ss.record_base_seq;
    m.record_max_seq = ss.record_max_seq;
    m.point_max_seq = 0;
    m.range_tombstones = ss.range_tombstones;
    m.prefix_length = 2;
    std::vector<size_t> live_parts;
    live_parts.reserve(ss.parts.size());
    for (size_t i = 0; i < ss.parts.size(); ++i) {
        if (ss.parts[i].any)
            live_parts.push_back(i);
    }
    uint64_t base_slot = 0;
    const std::vector<uint8_t>* prev_last = nullptr;
    for (size_t li = 0; li < live_parts.size(); ++li) {
        auto& part = ss.parts[live_parts[li]];
        m.has_point_deletions |= part.has_point_deletions;
        m.has_multi_versions |= part.has_multi_versions;
        m.has_merge_operands |= part.has_merge_operands;
        m.point_max_seq = std::max(m.point_max_seq, part.point_max_seq);
        m.published_key_ranges.emplace_back(part.first_key, part.last_key);
        const uint64_t delta_pages = (part.sstable_ids.front() - base_slot) * 16384ULL;
        for (const ChunkEntry& c : part.chunks) {
            ChunkEntry rc = c;
            rc.start_page_index -= delta_pages;
            rc.end_page_index -= delta_pages;
            if (rc.readable_end_page_index != 0)
                rc.readable_end_page_index -= delta_pages;
            m.chunks.push_back(std::move(rc));
        }
        if (prev_last != nullptr && !part.chunks.empty()) {
            // Partition-boundary separator: same rule as commit assembly.
            const std::vector<uint8_t>& nk = part.first_key;
            size_t d = 0;
            const size_t ml = std::min(nk.size(), prev_last->size());
            while (d < ml && nk[d] == (*prev_last)[d]) d++;
            m.chunk_separators.emplace_back(
                nk.begin(), nk.begin() + static_cast<ptrdiff_t>(std::min(d + 1, nk.size())));
        }
        for (const auto& s : part.seps) m.chunk_separators.push_back(s);
        m.valid_pages_bitmap.insert(m.valid_pages_bitmap.end(),
                                    part.valid_pages.begin(), part.valid_pages.end());
        // Every non-final partition occupies whole logical SST slots even if
        // its last physical file is short. The final assembly applies the same
        // padding. Without it, a recovered snapshot indexed later partitions'
        // chunks against bitmap bytes belonging to the wrong SST.
        if (li + 1 < live_parts.size()) {
            m.valid_pages_bitmap.resize(
                static_cast<size_t>(base_slot + part.sstable_ids.size()) *
                    (BucketMetadata::PAGES_PER_SSTABLE / 8),
                0);
        }
        base_slot += part.sstable_ids.size();
        m.sstable_ids.insert(m.sstable_ids.end(),
                             part.sstable_ids.begin(), part.sstable_ids.end());
        if (!part.chunks.empty()) prev_last = &part.last_key;
    }
    return m;
}

// Persist one partition in a position-independent form.  Its physical SST
// ids remain unchanged, while chunk page indices are rebased to slot zero.
// Recovery can therefore concatenate independently committed partitions in
// key order without rewriting an already durable fragment when an earlier
// partition grows or first becomes visible.
static BucketMetadata BuildSealFragment(const SealShared& ss, size_t part_id) {
    const auto& part = ss.parts.at(part_id);
    BucketMetadata fragment;
    fragment.bucket_id = ss.output_bucket_id;
    fragment.bucket_number = ss.output_bucket_number;
    fragment.file_number = ss.file_number;
    fragment.record_format = ss.record_format;
    fragment.page_format = kChecksummedPageFormat;
    fragment.checksum_kind = kXxh3PageChecksum;
    fragment.record_base_seq = ss.record_base_seq;
    fragment.record_max_seq = ss.record_max_seq;
    fragment.range_tombstones = ss.range_tombstones;
    fragment.has_point_deletions = part.has_point_deletions;
    fragment.has_multi_versions = part.has_multi_versions;
    fragment.has_merge_operands = part.has_merge_operands;
    fragment.point_max_seq = part.point_max_seq;
    fragment.prefix_length = 2;
    if (!part.any || part.sstable_ids.empty())
        return fragment;
    const uint64_t delta_pages =
        part.sstable_ids.front() * BucketMetadata::PAGES_PER_SSTABLE;
    fragment.chunks.reserve(part.chunks.size());
    for (const ChunkEntry& chunk : part.chunks) {
        if (chunk.start_page_index < delta_pages ||
            chunk.end_page_index < delta_pages ||
            (chunk.readable_end_page_index != 0 &&
             chunk.readable_end_page_index < delta_pages))
            std::abort();
        ChunkEntry local = chunk;
        local.start_page_index -= delta_pages;
        local.end_page_index -= delta_pages;
        if (local.readable_end_page_index != 0)
            local.readable_end_page_index -= delta_pages;
        fragment.chunks.push_back(std::move(local));
    }
    fragment.chunk_separators.reserve(part.seps.size());
    for (const auto& separator : part.seps) {
        fragment.chunk_separators.emplace_back(separator);
    }
    fragment.sstable_ids = part.sstable_ids;
    fragment.valid_pages_bitmap = part.valid_pages;
    fragment.published_key_ranges.emplace_back(part.first_key, part.last_key);
    return fragment;
}

// Exact route retirement is an external high-hash radix partition. Emit its
// final domains directly from each merge partition so the coordinator never
// writes a second, tagged copy merely to recover this prefix.
constexpr unsigned kTransferBucketBits = 6;
constexpr size_t kTransferBuckets = size_t{1} << kTransferBucketBits;
constexpr unsigned kRouteTransientBitsPerEntry = 1;
// The external journal exists specifically to keep route population off RAM.
// Its complete resident footprint -- producer blocks, admitted consumer
// vectors/relocation scratch, and map-resident destination routes whose source
// has not retired yet -- shares the one-bit route transition allowance. A
// small fixed floor keeps genuinely tiny folds from collapsing to page-sized
// direct I/O; it is overtaken by the population allowance at 64M entries and
// therefore cannot silently turn into multiple bits per entry at scale.
constexpr uint64_t kExternalRouteTransientMinimumBytes = 8ULL << 20;
// Merge ranges stage a small fixed batch per radix domain before taking the
// shared cohort-writer lock. This is configuration-sized (never item-sized),
// charged to the same route-memory gate, and amortizes writer synchronization
// without weakening the direct-I/O block size or external-memory invariant.
constexpr size_t kBottomEpochProducerStageRecords = 128;
// Scratch I/O deliberately uses the same conservative alignment as SST I/O.
// The route files are temporary, but allowing them through the page cache
// would turn disk workspace into unaccounted host-memory residency.
constexpr size_t kRouteScratchDirectAlignment = kPageSize;
// Keep the producer's aggregate direct-I/O working set bounded by live
// executor capacity, not by the number of radix domains.  One MiB is the
// measured efficient request size for this device class; four requests per
// live worker provide a finite queueing window without letting a wider radix
// consume the complete route-transition allowance in partial output blocks.
constexpr uint64_t kRouteScratchEfficientRequestBytes = 1ULL << 20;
constexpr uint64_t kRouteScratchRequestsPerWorker = 4;
// A finer radix is not useful concurrency when its partial-block matrix turns
// a sequential journal into page-sized I/O. Below 48 KiB, measured 1B folds
// multiplied direct writes sixfold (72k -> 440k) and stretched an otherwise
// identical fold from 21.8s to 53.8s. Prefer the coarsest geometry that keeps
// requests at least this large; only fall back below it when no representable
// domain plan can satisfy the same exact population-derived memory gate.
constexpr uint64_t kRouteScratchMinimumRequestBytes = 48ULL << 10;
constexpr uint32_t kRouteScratchBlockMagic = 0x4a525841u;  // "AXRJ"
constexpr uint32_t kProvenanceScratchBlockMagic = 0x50535841u;  // "AXSP"
constexpr uint16_t kRouteScratchBlockVersion = 1;

struct RouteScratchBlockHeader {
    uint32_t magic = 0;
    uint16_t version = kRouteScratchBlockVersion;
    uint16_t record_bytes = 0;
    uint32_t count = 0;
    uint32_t capacity = 0;
};
static_assert(sizeof(RouteScratchBlockHeader) == 16);

struct BottomEpochRouteExtent {
    uint64_t file_offset = 0;
    uint32_t records = 0;
    uint32_t next = UINT32_MAX;
};
static_assert(sizeof(BottomEpochRouteExtent) == 16);

constexpr uint32_t kNoBottomEpochRouteExtent = UINT32_MAX;

class DirectScratchBlock {
public:
    DirectScratchBlock() = default;
    explicit DirectScratchBlock(size_t bytes) { Reset(bytes); }
    ~DirectScratchBlock() { Release(); }
    DirectScratchBlock(const DirectScratchBlock&) = delete;
    DirectScratchBlock& operator=(const DirectScratchBlock&) = delete;
    DirectScratchBlock(DirectScratchBlock&& other) noexcept
        : data_(other.data_), bytes_(other.bytes_) {
        other.data_ = nullptr;
        other.bytes_ = 0;
    }
    DirectScratchBlock& operator=(DirectScratchBlock&& other) noexcept {
        if (this == &other) return *this;
        Release();
        data_ = other.data_;
        bytes_ = other.bytes_;
        other.data_ = nullptr;
        other.bytes_ = 0;
        return *this;
    }

    void Reset(size_t bytes) {
        if (data_ != nullptr || bytes == 0 ||
            bytes % kRouteScratchDirectAlignment != 0) {
            throw std::invalid_argument("invalid direct scratch block size");
        }
        void* allocation = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (allocation == MAP_FAILED) {
            throw std::bad_alloc();
        }
        NameAnonymousVma(allocation, bytes, "axiom-route-scratch");
        data_ = static_cast<uint8_t*>(allocation);
        bytes_ = bytes;
        // Fresh anonymous pages are already zeroed. Besides avoiding a
        // redundant faulting pass, mmap keeps the burst of one aligned block
        // per route domain out of ptmalloc's arenas. munmap below returns the
        // phase-bounded footprint to the kernel deterministically.
    }

    uint8_t* data() { return data_; }
    const uint8_t* data() const { return data_; }
    size_t size() const { return bytes_; }

    void DiscardResidentPages() noexcept {
        if (data_ != nullptr)
            (void)::madvise(data_, bytes_, MADV_DONTNEED);
    }

private:
    void Release() noexcept {
        if (data_ == nullptr) return;
        (void)::munmap(data_, bytes_);
        data_ = nullptr;
        bytes_ = 0;
    }

    uint8_t* data_ = nullptr;
    size_t bytes_ = 0;
};

// Exact page-backed ownership for scheduler object arrays. Their VMA size is
// known before admission, construction cannot acquire ptmalloc arena debt, and
// Clear returns every page at the route-epoch boundary.
template <typename T>
class RouteObjectArray {
public:
    RouteObjectArray() = default;
    ~RouteObjectArray() { Clear(); }
    RouteObjectArray(const RouteObjectArray&) = delete;
    RouteObjectArray& operator=(const RouteObjectArray&) = delete;
    RouteObjectArray(RouteObjectArray&& other) noexcept
        : data_(other.data_), count_(other.count_), bytes_(other.bytes_) {
        other.data_ = nullptr;
        other.count_ = 0;
        other.bytes_ = 0;
    }
    RouteObjectArray& operator=(RouteObjectArray&& other) noexcept {
        if (this == &other) return *this;
        Clear();
        data_ = other.data_;
        count_ = other.count_;
        bytes_ = other.bytes_;
        other.data_ = nullptr;
        other.count_ = 0;
        other.bytes_ = 0;
        return *this;
    }

    static size_t MappingBytes(size_t count) {
        if (count == 0 || count > SIZE_MAX / sizeof(T))
            throw std::length_error("route object array is too large");
        const size_t raw = count * sizeof(T);
        if (raw > SIZE_MAX - (kRouteScratchDirectAlignment - 1u))
            throw std::length_error("route object array alignment overflows");
        return (raw + kRouteScratchDirectAlignment - 1u) /
            kRouteScratchDirectAlignment * kRouteScratchDirectAlignment;
    }

    void Reset(size_t count, const char* vma_name) {
        if (data_ != nullptr || vma_name == nullptr) std::abort();
        const size_t bytes = MappingBytes(count);
        void* allocation = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (allocation == MAP_FAILED) throw std::bad_alloc();
        NameAnonymousVma(allocation, bytes, vma_name);
        data_ = static_cast<T*>(allocation);
        bytes_ = bytes;
        try {
            for (; count_ < count; ++count_)
                ::new (static_cast<void*>(data_ + count_)) T();
        } catch (...) {
            Clear();
            throw;
        }
    }

    void Clear() noexcept {
        if (data_ == nullptr) return;
        while (count_ != 0) data_[--count_].~T();
        (void)::munmap(data_, bytes_);
        data_ = nullptr;
        bytes_ = 0;
    }

    T& operator[](size_t index) {
        if (index >= count_) std::abort();
        return data_[index];
    }
    const T& operator[](size_t index) const {
        if (index >= count_) std::abort();
        return data_[index];
    }
    T* begin() { return data_; }
    T* end() { return data_ + count_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + count_; }
    size_t size() const { return count_; }
    size_t mapped_bytes() const { return bytes_; }
    explicit operator bool() const { return data_ != nullptr; }

private:
    T* data_ = nullptr;
    size_t count_ = 0;
    size_t bytes_ = 0;
};

static size_t DirectScratchRecordCapacity(size_t block_bytes,
                                          size_t record_bytes) {
    if (block_bytes < sizeof(RouteScratchBlockHeader) ||
        record_bytes == 0) {
        return 0;
    }
    return (block_bytes - sizeof(RouteScratchBlockHeader)) /
        record_bytes;
}

static size_t RouteScratchRecordCapacity(size_t block_bytes,
                                         size_t mask_bytes) {
    if (mask_bytes > SIZE_MAX - sizeof(uint64_t)) return 0;
    return DirectScratchRecordCapacity(
        block_bytes, sizeof(uint64_t) + mask_bytes);
}

static size_t AlignRouteScratchUp(size_t bytes) {
    if (bytes > SIZE_MAX - (kRouteScratchDirectAlignment - 1u))
        throw std::overflow_error("direct scratch alignment overflows");
    return (bytes + kRouteScratchDirectAlignment - 1u) /
        kRouteScratchDirectAlignment * kRouteScratchDirectAlignment;
}

static size_t BottomEpochRouteExtentPhysicalBytes(
    uint32_t records, size_t full_block_records, size_t direct_block_bytes,
    size_t mask_bytes) {
    if (records == 0 || records > full_block_records) std::abort();
    if (records == full_block_records) return direct_block_bytes;
    const size_t record_bytes = sizeof(uint64_t) + mask_bytes;
    if (records > (SIZE_MAX - sizeof(RouteScratchBlockHeader)) /
            record_bytes) {
        std::abort();
    }
    return AlignRouteScratchUp(
        sizeof(RouteScratchBlockHeader) +
        static_cast<size_t>(records) * record_bytes);
}

struct RouteTransientBudget {
    uint64_t involved_entries = 0;
    uint64_t bytes = 0;
    std::vector<uint32_t> levels;
};

static RouteTransientBudget BuildRouteTransientBudget(
    TRLMap& map, const std::vector<uint16_t>& input_values,
    const std::vector<uint8_t>& routed_inputs, uint16_t output_value,
    int consumed_level_idx, int consumed_level_idx2, bool allow_empty = false) {
    const auto layout = map.GetLevelLayout();
    std::vector<uint8_t> involved(layout.size(), 0);
    auto include_level = [&](uint32_t level) {
        if (level >= involved.size()) {
            throw std::out_of_range(
                "route transient budget names an absent TRL level");
        }
        involved[level] = 1;
    };
    auto include_value = [&](uint16_t value) {
        for (const auto& level : layout) {
            if (value >= level.cfg.valueMin &&
                value <= level.cfg.valueMax) {
                include_level(level.levelIdx);
                return;
            }
        }
        throw std::out_of_range(
            "route transient budget names an unroutable value");
    };

    include_value(output_value);
    for (size_t i = 0; i < input_values.size(); ++i) {
        if (i < routed_inputs.size() && routed_inputs[i])
            include_value(input_values[i]);
    }
    if (consumed_level_idx >= 0)
        include_level(static_cast<uint32_t>(consumed_level_idx));
    if (consumed_level_idx2 >= 0)
        include_level(static_cast<uint32_t>(consumed_level_idx2));

    RouteTransientBudget result;
    for (size_t level = 0; level < involved.size(); ++level) {
        if (!involved[level]) continue;
        const uint64_t entries = map.GetLevelPackedEntryCount(level);
        if (entries > UINT64_MAX - result.involved_entries)
            throw std::overflow_error(
                "route transient population overflows");
        result.involved_entries += entries;
        result.levels.push_back(static_cast<uint32_t>(level));
    }
    if (result.involved_entries >
        (UINT64_MAX - 7u) / kRouteTransientBitsPerEntry) {
        throw std::overflow_error("route transient budget overflows");
    }
    const uint64_t bits =
        result.involved_entries * kRouteTransientBitsPerEntry;
    result.bytes = bits / 8u + static_cast<uint64_t>((bits & 7u) != 0);
    if (result.bytes == 0 && !allow_empty)
        throw std::logic_error("route transfer has no involved entries");
    return result;
}

static uint64_t InlineJournalLimitForBudget(
    uint64_t total_bytes, size_t mask_bytes, size_t route_workers,
    uint64_t* fixed_reserve_bytes) {
    if (mask_bytes > UINT64_MAX / 8u) {
        throw std::overflow_error("route workspace reserve overflows");
    }
    const uint64_t input_slots = static_cast<uint64_t>(mask_bytes) * 8u;
    if (input_slots >
        (UINT64_MAX - detail::kPublishedRadixFixedScratchBytes) / 24u) {
        throw std::overflow_error("route workspace reserve overflows");
    }
    // Even a two-record relocation can enter the fixed-stack radix sorter.
    // Funding only the input-slot arrays admitted tiny jobs whose concurrent
    // sort workspaces were much larger than their population-derived limit.
    // Reserve that fixed cost before sizing journals; an unfundable transfer
    // uses the existing exact/streaming protocol instead of enlarging its cap.
    const uint64_t fixed_per_worker =
        detail::kPublishedRadixFixedScratchBytes + input_slots * 24u;
    if (fixed_per_worker != 0 &&
        route_workers > UINT64_MAX / fixed_per_worker) {
        throw std::overflow_error("route workspace reserve overflows");
    }
    const uint64_t fixed =
        static_cast<uint64_t>(route_workers) * fixed_per_worker;
    if (fixed_reserve_bytes != nullptr) *fixed_reserve_bytes = fixed;
    if (fixed >= total_bytes) return 0;
    // The relocation primitive's variable workspace is never larger than the
    // compact input vectors it processes. Keep at most half of the remaining
    // budget in journal buffers; the other half funds that simultaneously
    // live workspace. Fixed sorting and per-input arrays are reserved above.
    return (total_bytes - fixed) / 2u;
}
struct TransferSourceRecord {
    uint64_t hash;
    uint16_t value;
    uint16_t reserved16 = 0;
    uint32_t reserved32 = 0;
};
static_assert(sizeof(TransferSourceRecord) == 16);

// Everything a partition merge produces besides the sstable/.trl files it
// writes itself: the run-level metadata streams. The caller concatenates
// these across partitions IN PARTITION ORDER and end-writes them at commit
// (docs/partitioned_merges.md); with one partition the concatenation is the
// identity.
// Each worker updates both ends of its result on every key. Adjacent results
// must not share cache lines; the coordinator reads them after workers join.
struct alignas(64) PartitionOutput {
    // Keys route-flipped inline during the body (arch v2 4b): the merge
    // inserts each 65k hash batch's output routes and removes the same
    // hashes' input routes as it emits, so the end-of-merge sweep is gone.
    uint64_t keys_flipped = 0;
    // Stable-bottom keys whose existing route witness required no insert,
    // refresh, or source retirement.  They remain in the per-SST recovery
    // witness but never enter the transient relocation journal.
    uint64_t route_relocations_omitted = 0;
    // ESTIMATOR A (exact, merge-local): output keys the RESIDENT bottom run already carried.
    // The merge already knows this per key -- matched_cursors lists every input holding it --
    // so overlap costs a pointer comparison. n_output = n_res + n_batch - overlap exactly,
    // with no dedup ratio and no FPR correction. Its limitation is timing, not accuracy:
    // it is only known once the merge has run, so it can only inform the NEXT birth.
    uint64_t keys_overlap_resident = 0;
    uint64_t keys_seen_for_overlap = 0;
    // Final alias-safe hash-domain scratch, emitted directly by the merge.
    // Every physical source KV contributes one full hash plus its route value
    // (including same-key duplicates). The coordinator installs every output
    // route in one domain before retiring that domain's exact source records.
    std::array<std::string, kTransferBuckets> output_domain_paths;
    std::array<std::string, kTransferBuckets> source_domain_paths;
    std::array<uint64_t, kTransferBuckets> output_domain_counts{};
    std::array<uint64_t, kTransferBuckets> source_domain_counts{};
    std::vector<uint64_t> source_hash_counts;
    uint64_t output_hash_count = 0;
    // Deep resident-retention path: hashes for output keys absent from the
    // retained resident generation. They are not inserted until the complete
    // output is registered, so no route can name unwritten output data.
    // Wait-site attribution for the merge body (seconds). Thread-state
    // sampling showed partition workers ~40% CPU, ~0% disk-wait, ~55%
    // SLEEPING mid-body; these accumulators name the sleep.
    double t_flip = 0;        // flip JOIN waits on the merge thread (critical path)
    double t_flip_worker = 0; // wall time inside PutHashBatch on the flip worker
    double t_acquire = 0;  // AsyncPageWriter::Acquire backpressure
    double t_drain = 0;    // AsyncPageWriter::Drain at rollover/end
    double t_fsync = 0;    // fsync(sstable_fd)
    double t_trlseg = 0;   // WriteSstableTrlSegment (compress+write+fsync .trl)
    double t_refill = 0;   // SortedRunReader::RefillBuffer (incl. prefetch wait)
    // Producer time blocked on bounded route-write admission, reuse of a
    // domain's single direct block, or the cohort's final async write drain.
    double t_route_scratch = 0;
    BucketMetadataBytes valid_pages;
    BucketMetadataVector<ChunkEntry> chunk_objects;  // page indices in the partition's ID space until commit rebases them
    BucketMetadataVector<BucketMetadataBytes> chunk_seps;
    BucketMetadataVector<uint64_t> sstable_ids;
    std::vector<uint8_t> first_key;          // first/last emitted key: commit derives the
    std::vector<uint8_t> last_key;           // partition-boundary chunk separators from these
    uint64_t keys_consumed = 0;
    uint64_t tombstones_dropped = 0;
    uint64_t range_keys_dropped = 0;
    uint32_t has_point_deletions = 0;
    uint32_t has_multi_versions = 0;
    uint32_t has_merge_operands = 0;
    uint64_t point_max_seq = 0;
};

// Every producer block for a cohort lives in one direct-I/O container. Blocks
// carry their domain through the bounded extent index below, so logical route
// granularity no longer creates one open file descriptor (or one file) per
// hash prefix.
struct BottomEpochRouteScratchFile {
    std::string path;
    int fd = -1;
    std::atomic<uint64_t> next_offset{0};
    bool path_handed_off = false;

    ~BottomEpochRouteScratchFile() {
        if (fd >= 0) axiom::storage::close(fd);
        if (!path_handed_off && !path.empty()) axiom::storage::unlink(path.c_str());
    }
};

struct BottomEpochRouteWork {
    BottomEpochRouteScratchFile* scratch = nullptr;
    uint32_t next_extent = kNoBottomEpochRouteExtent;
    size_t scheduler_domain = 0;
    size_t key_epoch = 0;
    uint64_t remaining = 0;
    size_t active_count = 0;
    uint64_t active_memory_bytes = 0;
    ExternalRouteInnerPlan inner_plan;
    // Allocator-visible old/new chunk overlap and lazy-widen parent workspace
    // for this complete hash domain. It is reserved in every slice because a
    // producer-block boundary need not coincide with a migration parent.
    uint64_t map_transient_bytes = 0;
    uint64_t completed_inserted_routes = 0;
    uint64_t completed_deferred_routes = 0;
    bool memory_waiting = false;
    std::chrono::steady_clock::time_point memory_wait_begin;
};

// One direct writer is shared by every key range in a routing cohort. The
// domain mutex protects its aligned block and extent chain. Disjoint pwrite
// offsets let all domains use the cohort's single scratch container without a
// file-position lock.
struct BottomEpochRouteDomainWriter {
    std::mutex mutex;
    std::condition_variable write_complete;
    BottomEpochRouteScratchFile* scratch = nullptr;
    DirectScratchBlock block;
    size_t fill = 0;
    uint64_t records = 0;
    uint64_t physical_bytes = 0;
    uint32_t first_extent = kNoBottomEpochRouteExtent;
    uint32_t last_extent = kNoBottomEpochRouteExtent;
    // Valid only while write_inflight is true. Keeping the physical length in
    // the already-mapped writer lets the executor closure capture only two
    // references, avoiding one heap allocation for every direct block.
    size_t write_block_bytes = 0;
    bool write_inflight = false;
    std::exception_ptr write_error;
};

struct BottomEpochRouteCohort {
    size_t expected_producers = 0;
    size_t arrived_producers = 0;
    bool released = false;
    bool writers_finalizing = false;
    bool writers_finalized = false;
    uint64_t producer_buffer_bytes = 0;
    std::unique_ptr<BottomEpochRouteScratchFile> scratch;
    RouteObjectArray<BottomEpochRouteDomainWriter> writers;
    size_t writer_count = 0;
};

struct BottomEpochRouteProducerStaging {
    size_t records_per_domain = 0;
    RouteProducerFills fills;
    RouteProducerHashes hashes;
    RouteProducerMasks masks;
};

struct BottomEpochRouteTransfer {
    ~BottomEpochRouteTransfer();
    struct Domain {
        bool active = false;
        bool admitted = false;
        bool mutation_complete = true;
        bool retired = false;
        uint64_t journal_routes = 0;
        uint64_t debt_reserved_bytes = 0;
        uint64_t inserted_routes = 0;
        uint64_t deferred_routes = 0;
        BottomEpochRouteWork work;
        bool work_ready = false;
        // The single correctness cohort produces exactly one journal chain
        // for this domain. A partial slice returns that same chain here; a
        // deque would allocate one heap block for every domain before any
        // route work exists.
        BottomEpochRouteWork* pending = nullptr;
    };

    struct RetirementDomain {
        bool active = false;
        bool submitted = false;
        bool retired = false;
    };

    TRLMap* map = nullptr;
    CompactionRoutePipeline* pipeline = nullptr;
    CompactionRoutePipeline::BatchHandle batch;
    std::vector<uint16_t> input_values;
    // Inputs which the relocation primitive can actually mutate. Values in
    // deferred_source_level are only population-counted during relocation and
    // are cleared later by the independently coarser retirement domains.
    std::vector<uint16_t> mutation_input_values;
    size_t mask_bytes = 0;
    bool has_discard_bit = false;
    unsigned domain_bits = 0;
    unsigned mutation_chunk_prefix_bits = 0;
    bool inner_parallel_enabled = false;
    size_t route_domain_count = 0;
    unsigned retirement_domain_bits = 0;
    size_t retirement_domain_count = 0;
    size_t route_domains_per_retirement_domain = 0;
    size_t producer_block_records = 0;
    // Physical producer blocks remain small enough for the complete
    // cohort-by-domain buffer matrix to fit the shared gate. Consumers may
    // coalesce adjacent physical blocks into this separately charged bounce
    // buffer without admitting any additional route records.
    size_t direct_block_bytes = 0;
    size_t direct_read_bytes = 0;
    uint16_t output_value = 0;
    uint32_t destination_bits_per_entry = 0;
    uint64_t destination_chunks_per_domain = 0;
    bool refresh_stable_routes = false;
    int32_t deferred_source_level = -1;
    uint64_t involved_entries = 0;
    uint64_t population_budget_bytes = 0;
    uint64_t memory_limit_bytes = 0;
    uint64_t producer_buffer_bytes_per_cohort = 0;
    uint64_t producer_staging_bytes_per_partition = 0;
    uint64_t producer_staging_reserved_bytes = 0;
    uint64_t scheduler_metadata_bytes = 0;
    DirectScratchBlock extent_index;
    BottomEpochRouteExtent* extents = nullptr;
    size_t extent_capacity = 0;
    std::atomic<size_t> next_extent{0};
    uint64_t extent_index_bytes = 0;

    // Direct writes run on the otherwise-idle route executor during merge
    // production. The permit count is the executor's live worker count, so
    // queued task/control memory and device queue depth are both bounded by
    // runtime ownership rather than a tuned constant.
    std::mutex producer_write_mutex;
    std::condition_variable producer_write_available;
    size_t producer_write_tasks_inflight = 0;
    size_t producer_write_tasks_peak = 0;
    size_t producer_write_task_limit = 0;

    std::mutex domain_mutex;
    // Protected by domain_mutex. A failed retirement keeps its domain debt
    // charged and stops successor submission after accepted callbacks drain.
    bool terminal_retirement_failure = false;
    RouteObjectArray<Domain> domains;
    RouteObjectArray<RetirementDomain> retirement_domains;
    size_t next_schedule_domain = 0;
    size_t next_schedule_retirement_domain = 0;
    size_t active_tasks = 0;
    size_t peak_active_tasks = 0;
    size_t admitted_domains = 0;
    size_t peak_admitted_domains = 0;
    size_t active_retirements = 0;
    size_t peak_active_retirements = 0;
    std::chrono::steady_clock::time_point retirement_begin{};
    uint64_t retirement_wall_ns = 0;
    uint64_t retirement_reclaim_ns = 0;
    std::unique_ptr<TRLMap::PublishedSourceRetirementEpoch>
        source_retirement_epoch;
    std::mutex memory_mutex;
    uint64_t memory_live_bytes = 0;
    uint64_t memory_peak_bytes = 0;
    uint64_t map_debt_live_bytes = 0;
    uint64_t map_debt_peak_bytes = 0;
    uint64_t map_transient_reserve_peak_bytes = 0;
    size_t producer_partition_count = 0;
    std::vector<size_t> producer_cohorts;
    std::vector<BottomEpochRouteCohort> cohorts;
    size_t next_cohort_to_release = 0;

    std::atomic<uint64_t> producer_partitions{0};
    std::atomic<uint64_t> key_epochs{0};
    std::atomic<uint64_t> work_items{0};
    std::atomic<uint64_t> tasks{0};
    std::atomic<uint64_t> whole_slices{0};
    std::atomic<uint64_t> partial_slices{0};
    std::atomic<uint64_t> adaptive_slices{0};
    std::atomic<uint64_t> target_tasks_peak{0};
    std::atomic<uint64_t> memory_deferrals{0};
    std::atomic<uint64_t> batches{0};
    std::atomic<uint64_t> output_routes{0};
    std::atomic<uint64_t> source_routes{0};
    std::atomic<uint64_t> inserted_routes{0};
    std::atomic<uint64_t> reused_routes{0};
    std::atomic<uint64_t> refreshed_routes{0};
    std::atomic<uint64_t> fused_routes{0};
    std::atomic<uint64_t> removed_routes{0};
    std::atomic<uint64_t> deferred_routes{0};
    std::atomic<uint64_t> retired_routes{0};
    std::atomic<uint64_t> retired_domains{0};
    std::atomic<uint64_t> retirement_ns{0};
    std::atomic<uint64_t> memory_wait_ns{0};
    std::atomic<uint64_t> sort_ns{0};
    std::atomic<uint64_t> insert_ns{0};
    std::atomic<uint64_t> fused_ns{0};
    std::atomic<uint64_t> remove_ns{0};
    std::atomic<uint64_t> read_ns{0};
    std::atomic<uint64_t> read_syscall_ns{0};
    std::atomic<uint64_t> read_copy_ns{0};
    std::atomic<uint64_t> read_alloc_ns{0};
    std::atomic<uint64_t> read_open_ns{0};
    std::atomic<uint64_t> read_close_ns{0};
    std::atomic<uint64_t> read_ops{0};
    std::atomic<uint64_t> read_bytes{0};
    std::atomic<uint64_t> read_requests_active{0};
    std::atomic<uint64_t> read_requests_peak{0};
    std::atomic<uint64_t> read_open_ops{0};
    std::atomic<uint64_t> producer_create_ops{0};
    std::atomic<uint64_t> producer_create_ns{0};
    std::atomic<uint64_t> producer_write_ops{0};
    std::atomic<uint64_t> producer_write_bytes{0};
    std::atomic<uint64_t> producer_payload_bytes{0};
    std::atomic<uint64_t> producer_padding_bytes{0};
    std::atomic<uint64_t> producer_write_ns{0};
    std::atomic<uint64_t> producer_write_queue_wait_ns{0};
    std::atomic<uint64_t> producer_write_reuse_wait_ns{0};
    std::atomic<uint64_t> producer_write_drain_ns{0};
    std::atomic<uint64_t> producer_write_tasks{0};
    std::atomic<uint64_t> producer_close_ns{0};
    std::atomic<uint64_t> producer_lock_contended{0};
    std::atomic<uint64_t> producer_lock_wait_ns{0};
    std::atomic<uint64_t> producer_lock_acquisitions{0};
    std::atomic<uint64_t> producer_stage_flushes{0};
    std::atomic<uint64_t> producer_stage_records{0};
    std::atomic<uint64_t> producer_stage_deferred_flushes{0};
    std::atomic<uint64_t> producer_stage_deferred_records{0};
    std::atomic<uint64_t> producer_stage_backpressure_flushes{0};
    std::atomic<uint64_t> scratch_live_bytes{0};
    std::atomic<uint64_t> scratch_peak_bytes{0};
    std::atomic<uint64_t> insert_lock_acquisitions{0};
    std::atomic<uint64_t> insert_lock_contended{0};
    std::atomic<uint64_t> insert_lock_wait_ns{0};
    std::atomic<uint64_t> insert_lock_hold_ns{0};
    std::atomic<uint64_t> insert_resident_entries_read{0};
    std::atomic<uint64_t> insert_result_entries_written{0};
    std::atomic<uint64_t> insert_allocated_bytes{0};
    std::atomic<uint64_t> insert_inplace_chunks{0};
    std::atomic<uint64_t> insert_inplace_newcomers{0};
    std::atomic<uint64_t> insert_inplace_allocation_bytes_avoided{0};
    std::atomic<uint64_t> insert_stream_chunks{0};
    std::atomic<uint64_t> fused_lock_acquisitions{0};
    std::atomic<uint64_t> fused_lock_contended{0};
    std::atomic<uint64_t> fused_lock_wait_ns{0};
    std::atomic<uint64_t> fused_lock_hold_ns{0};
    std::atomic<uint64_t> fused_resident_entries_read{0};
    std::atomic<uint64_t> fused_result_entries_written{0};
    std::atomic<uint64_t> fused_allocated_bytes{0};
    std::atomic<uint64_t> inner_parallel_domains{0};
    std::atomic<uint64_t> inner_tasks{0};
    std::atomic<uint64_t> inner_peak_lanes{1};
    std::atomic<uint64_t> inner_partition_ns{0};

    // Protected by domain_mutex. Integrating active_tasks over wall time
    // distinguishes CPU work from a conveyor which repeatedly runs out of
    // admitted work while producers or memory ownership serialize progress.
    std::chrono::steady_clock::time_point activity_begin;
    std::chrono::steady_clock::time_point activity_sample;
    uint64_t activity_lane_ns = 0;
    uint64_t activity_zero_ns = 0;
    uint64_t activity_below_target_ns = 0;
    size_t activity_target = 0;
    bool activity_started = false;
};

BottomEpochRouteTransfer::~BottomEpochRouteTransfer() {
    if (pipeline == nullptr || !batch) return;
    // Producers have joined before CompactRuns unwinds. Keep the objects
    // borrowed by submitted consumers alive through their completion too.
    try { pipeline->Wait(batch); }
    catch (const IoShutdownError&) {}
    catch (const CompactionStopped&) {}
    catch (...) { std::abort(); }
    if (memory_live_bytes == 0) return;
    if (current_io_retry_context == nullptr || !current_io_retry_context->terminal_routing_stop())
        std::abort();
    if (active_tasks != 0 || active_retirements != 0 || producer_write_tasks_inflight != 0)
        std::abort();
    bool all_unlinked = true;
    for (auto& cohort : cohorts) {
        cohort.writers.Clear();
        if (cohort.scratch) {
            if (cohort.scratch->fd >= 0)
                axiom::storage::close(std::exchange(cohort.scratch->fd, -1));
            if (!cohort.scratch->path.empty()) {
                if (axiom::storage::unlink(cohort.scratch->path.c_str()) == 0 || errno == ENOENT)
                    cohort.scratch->path_handed_off = true;
                else all_unlinked = false;
            }
        }
    }
    domains.Clear();
    retirement_domains.Clear();
    std::vector<BottomEpochRouteCohort>{}.swap(cohorts);
    std::vector<size_t>{}.swap(producer_cohorts);
    extent_index = DirectScratchBlock{};
    extents = nullptr;
    if (all_unlinked) pipeline->AccountScratchUnlink(scratch_live_bytes.exchange(0));
    // Entries still owned by the terminal routing map remain charged until
    // Database physically retires that map. Only scratch is free at this join.
    if (memory_live_bytes < map_debt_live_bytes) std::abort();
    pipeline->ReleaseRouteMemory(memory_live_bytes - map_debt_live_bytes, 0, 0);
    memory_live_bytes = map_debt_live_bytes;
}

static void AccountBottomEpochScratchWrite(
    BottomEpochRouteTransfer& transfer, uint64_t bytes) {
    const uint64_t prior = transfer.scratch_live_bytes.fetch_add(
        bytes, std::memory_order_relaxed);
    if (prior > UINT64_MAX - bytes) std::abort();
    uint64_t peak = transfer.scratch_peak_bytes.load(
        std::memory_order_relaxed);
    while (prior + bytes > peak &&
           !transfer.scratch_peak_bytes.compare_exchange_weak(
               peak, prior + bytes, std::memory_order_relaxed)) {}
    transfer.pipeline->AccountScratchWrite(bytes);
}

// domain_mutex must be held whenever the activity clock is advanced.
static void SampleBottomEpochActivityLocked(
    BottomEpochRouteTransfer& transfer) {
    const auto now = std::chrono::steady_clock::now();
    if (!transfer.activity_started) {
        transfer.activity_begin = now;
        transfer.activity_sample = now;
        transfer.activity_started = true;
        return;
    }
    const uint64_t elapsed = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now - transfer.activity_sample).count());
    if (transfer.active_tasks != 0 &&
        elapsed > UINT64_MAX / transfer.active_tasks) {
        std::abort();
    }
    transfer.activity_lane_ns += elapsed * transfer.active_tasks;
    if (transfer.active_tasks == 0) transfer.activity_zero_ns += elapsed;
    if (transfer.active_tasks < transfer.activity_target)
        transfer.activity_below_target_ns += elapsed;
    transfer.activity_sample = now;
}

static uint64_t BottomEpochMemoryBytes(size_t count, size_t mask_bytes,
                                       bool stable_reuse_possible,
                                       size_t direct_block_bytes,
                                       uint64_t map_transient_bytes) {
    if (count > UINT64_MAX / (sizeof(uint64_t) + mask_bytes))
        return UINT64_MAX;
    const uint64_t input = static_cast<uint64_t>(count) *
        (sizeof(uint64_t) + static_cast<uint64_t>(mask_bytes));
    const uint64_t scratch = TRLMap::PublishedRelocationScratchUpperBound(
        count, mask_bytes, stable_reuse_possible,
        /*packed_sources_only=*/true);
    if (scratch > UINT64_MAX - input) return UINT64_MAX;
    const uint64_t vectors_and_scratch = input + scratch;
    if (direct_block_bytes > UINT64_MAX - vectors_and_scratch)
        return UINT64_MAX;
    const uint64_t with_direct =
        vectors_and_scratch + direct_block_bytes;
    return map_transient_bytes > UINT64_MAX - with_direct
        ? UINT64_MAX : with_direct + map_transient_bytes;
}

static size_t BottomEpochBatchCount(const BottomEpochRouteTransfer& transfer,
                                    uint64_t remaining,
                                    uint64_t byte_limit,
                                    uint64_t map_transient_bytes) {
    const bool stable_reuse = transfer.has_discard_bit || std::find(
        transfer.input_values.begin(), transfer.input_values.end(),
        transfer.output_value) != transfer.input_values.end();
    size_t hi = static_cast<size_t>(std::min<uint64_t>(
        remaining, static_cast<uint64_t>(SIZE_MAX)));
    if (BottomEpochMemoryBytes(hi, transfer.mask_bytes, stable_reuse,
                               transfer.direct_read_bytes,
                               map_transient_bytes) <=
        byte_limit)
        return hi;
    if (BottomEpochMemoryBytes(1, transfer.mask_bytes, stable_reuse,
                               transfer.direct_read_bytes,
                               map_transient_bytes) >
        byte_limit)
        return 0;
    size_t lo = 1;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        if (BottomEpochMemoryBytes(mid, transfer.mask_bytes, stable_reuse,
                                   transfer.direct_read_bytes,
                                   map_transient_bytes) <=
            byte_limit)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static void ReadDirectScratchExact(int fd, DirectScratchBlock& block,
                                   size_t bytes, const char* what) {
    if (bytes == 0 || bytes > block.size() ||
        bytes % kRouteScratchDirectAlignment != 0) {
        throw std::invalid_argument("invalid direct scratch read size");
    }
    size_t offset = 0;
    while (offset < bytes) {
        const size_t remaining = bytes - offset;
        IoScope io(IoAccount::kCompactRead, remaining, 1, CurrentIoMaxTransferBytes());
        const ssize_t n = axiom::storage::read(fd, block.data() + offset, remaining);
        const int read_error = n < 0 ? (errno ? errno : EIO) : 0;
        io.Settle(n);
        if (n > 0) {
            const size_t consumed = static_cast<size_t>(n);
            // A continued O_DIRECT operation must retain aligned address,
            // length, and file offset. A non-aligned short transfer cannot be
            // completed without silently falling back through buffered I/O.
            if (consumed > remaining)
                throw std::runtime_error("oversized direct route-scratch read");
            if (consumed != remaining && consumed % kRouteScratchDirectAlignment != 0)
                FailIoTerminal(EILSEQ, "compaction-provenance-short-read");
            offset += consumed;
            continue;
        }
        if (read_error == EINTR) continue;
        // Every requested block was already emitted and closed by its
        // producer. EOF is missing required scratch bytes, not clean end of
        // input. A transport refusal retains its actual errno; never retry the
        // whole partially published route transfer from this boundary.
        if (IoErrnoIsBug(read_error))
            throw std::system_error(read_error, std::system_category(), what);
        FailIoTerminal(n == 0 ? EILSEQ : read_error, "compaction-provenance-read");
    }
}

static void PreadDirectScratchExact(BottomEpochRouteTransfer& transfer,
                                    int fd, DirectScratchBlock& block,
                                    size_t bytes, uint64_t file_offset,
                                    const char* what) {
    if (fd < 0 || bytes == 0 || bytes > block.size() ||
        bytes % kRouteScratchDirectAlignment != 0 ||
        file_offset % kRouteScratchDirectAlignment != 0 ||
        file_offset >
            static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        bytes > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) -
            file_offset) {
        throw std::invalid_argument("invalid direct scratch pread");
    }
    size_t consumed_total = 0;
    while (consumed_total < bytes) {
        const size_t remaining = bytes - consumed_total;
        IoScope io(IoAccount::kCompactRead, remaining, 1, CurrentIoMaxTransferBytes());
        const ssize_t n = [&] {
            // Count execution after I/O admission, not queued tasks or permits.
            const uint64_t active = transfer.read_requests_active.fetch_add(
                1, std::memory_order_relaxed) + 1;
            uint64_t peak = transfer.read_requests_peak.load(std::memory_order_relaxed);
            while (peak < active && !transfer.read_requests_peak.compare_exchange_weak(
                    peak, active, std::memory_order_relaxed)) {}
            struct IssuedRead {
                std::atomic<uint64_t>& active;
                ~IssuedRead() { active.fetch_sub(1, std::memory_order_relaxed); }
            } issued{transfer.read_requests_active};
            return axiom::storage::pread(
                fd, block.data() + consumed_total, remaining,
                static_cast<off_t>(file_offset + consumed_total));
        }();
        io.Settle(n);
        if (n > 0) {
            const size_t consumed = static_cast<size_t>(n);
            if (consumed > remaining ||
                (consumed != remaining &&
                 consumed % kRouteScratchDirectAlignment != 0)) {
                throw std::runtime_error(
                    "unaligned short direct route-scratch pread");
            }
            consumed_total += consumed;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        throw std::runtime_error(std::string("short ") + what +
                                 " direct pread");
    }
}

static uint64_t WriteBottomEpochScratchExact(
    BottomEpochRouteDomainWriter& writer, size_t bytes) {
    if (writer.scratch == nullptr || writer.scratch->fd < 0 ||
        bytes == 0 || bytes > writer.block.size() ||
        bytes % kRouteScratchDirectAlignment != 0) {
        std::abort();
    }
    const uint64_t file_offset = writer.scratch->next_offset.fetch_add(
        bytes, std::memory_order_relaxed);
    if (file_offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        bytes > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) -
            file_offset) {
        std::abort();
    }
    size_t offset = 0;
    uint64_t attempt = 0;
    while (offset < bytes) {
        const size_t remaining = bytes - offset;
        IoScope io(IoAccount::kCompactWrite, remaining, 1, CurrentIoMaxTransferBytes());
        const ssize_t n = axiom::storage::pwrite(
            writer.scratch->fd, writer.block.data() + offset, remaining,
            static_cast<off_t>(file_offset + offset));
        io.Settle(n);
        if (n > 0) {
            const size_t consumed = static_cast<size_t>(n);
            if (consumed > remaining ||
                (consumed != remaining &&
                 consumed % kRouteScratchDirectAlignment != 0)) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: unaligned short direct "
                                 "bottom-epoch route write"
                              << std::endl;
                });
                std::abort();
            }
            offset += consumed;
            continue;
        }
        const int e = errno ? errno : EIO;
        if (e == EINTR) continue;
        if (IoErrnoIsBug(e)) std::abort();
        IoRetryBackoff(
            "bottom-epoch-route-write", e, ++attempt,
            writer.scratch->path.c_str());
    }
    return file_offset;
}

struct BottomEpochPreparedWrite {
    size_t count = 0;
    size_t block_bytes = 0;
};

// writer.mutex is held and no write is in flight. A full block retains the
// fixed producer layout. Only a tail compacts its mask stream to the capacity
// encoded by the shorter aligned transfer.
static BottomEpochPreparedWrite PrepareBottomEpochDomainWriteLocked(
    const BottomEpochRouteTransfer& transfer,
    BottomEpochRouteDomainWriter& writer) {
    const size_t count = writer.fill;
    if (count == 0 || writer.write_inflight || writer.write_error ||
        count > transfer.producer_block_records ||
        writer.block.size() != transfer.direct_block_bytes) {
        std::abort();
    }
    const size_t record_bytes = sizeof(uint64_t) + transfer.mask_bytes;
    const size_t block_bytes = count == transfer.producer_block_records
        ? transfer.direct_block_bytes
        : AlignRouteScratchUp(
              sizeof(RouteScratchBlockHeader) + count * record_bytes);
    const size_t block_capacity = RouteScratchRecordCapacity(
        block_bytes, transfer.mask_bytes);
    if (block_bytes > writer.block.size() || block_capacity < count ||
        block_capacity > transfer.producer_block_records) {
        std::abort();
    }
    if (block_capacity != transfer.producer_block_records) {
        uint8_t* hash_base =
            writer.block.data() + sizeof(RouteScratchBlockHeader);
        std::memmove(
            hash_base + block_capacity * sizeof(uint64_t),
            hash_base +
                transfer.producer_block_records * sizeof(uint64_t),
            count * transfer.mask_bytes);
    }
    RouteScratchBlockHeader header;
    header.magic = kRouteScratchBlockMagic;
    header.record_bytes = static_cast<uint16_t>(record_bytes);
    header.count = static_cast<uint32_t>(count);
    header.capacity = static_cast<uint32_t>(block_capacity);
    std::memcpy(writer.block.data(), &header, sizeof(header));
    return {count, block_bytes};
}

// writer.mutex is held. Publish an extent only after its direct write has
// completed, so a consumer can never observe an unwritten offset.
static void CompleteBottomEpochDomainWriteLocked(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteDomainWriter& writer,
    BottomEpochPreparedWrite prepared, uint64_t file_offset,
    uint64_t write_ns) {
    const size_t count = prepared.count;
    const size_t block_bytes = prepared.block_bytes;
    const size_t record_bytes = sizeof(uint64_t) + transfer.mask_bytes;
    if (!writer.write_inflight || writer.fill != count || count == 0 ||
        block_bytes == 0 || writer.write_block_bytes != block_bytes) {
        std::abort();
    }
    transfer.producer_write_ns.fetch_add(
        write_ns, std::memory_order_relaxed);
    transfer.producer_write_ops.fetch_add(1, std::memory_order_relaxed);
    transfer.producer_write_bytes.fetch_add(
        block_bytes, std::memory_order_relaxed);
    const uint64_t payload = static_cast<uint64_t>(count) * record_bytes;
    if (payload + sizeof(RouteScratchBlockHeader) > block_bytes)
        std::abort();
    transfer.producer_payload_bytes.fetch_add(
        payload, std::memory_order_relaxed);
    transfer.producer_padding_bytes.fetch_add(
        block_bytes - sizeof(RouteScratchBlockHeader) - payload,
        std::memory_order_relaxed);
    AccountBottomEpochScratchWrite(transfer, block_bytes);
    const size_t extent_index = transfer.next_extent.fetch_add(
        1, std::memory_order_relaxed);
    if (extent_index >= transfer.extent_capacity ||
        extent_index >= kNoBottomEpochRouteExtent ||
        transfer.extents == nullptr || block_bytes > UINT32_MAX ||
        count > UINT32_MAX) {
        std::abort();
    }
    transfer.extents[extent_index] = BottomEpochRouteExtent{
        file_offset, static_cast<uint32_t>(count),
        kNoBottomEpochRouteExtent};
    if (writer.last_extent == kNoBottomEpochRouteExtent) {
        if (writer.first_extent != kNoBottomEpochRouteExtent) std::abort();
        writer.first_extent = static_cast<uint32_t>(extent_index);
    } else {
        if (writer.last_extent >= transfer.extent_capacity ||
            transfer.extents[writer.last_extent].next !=
                kNoBottomEpochRouteExtent) {
            std::abort();
        }
        transfer.extents[writer.last_extent].next =
            static_cast<uint32_t>(extent_index);
    }
    writer.last_extent = static_cast<uint32_t>(extent_index);
    if (writer.physical_bytes > UINT64_MAX - block_bytes) std::abort();
    writer.physical_bytes += block_bytes;
    // A completed full block is immutable on disk. Keeping its anonymous
    // pages resident until this domain happens to fill the next block made
    // every once-touched writer look permanently full at the fold HWM. Drop
    // them now; subsequent producer stores fault back only the pages holding
    // the next partial block, already zeroed by the kernel.
    writer.block.DiscardResidentPages();
    writer.fill = 0;
    writer.write_block_bytes = 0;
}

// writer_lock owns writer.mutex. The wait releases that mutex, allowing the
// route worker which owns the writer's current block to publish its extent.
static uint64_t WaitBottomEpochDomainWriteLocked(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteDomainWriter& writer,
    std::unique_lock<std::mutex>& writer_lock) {
    if (!writer_lock.owns_lock()) std::abort();
    if (!writer.write_inflight) {
        if (writer.write_error) std::rethrow_exception(writer.write_error);
        return 0;
    }
    const auto wait_begin = std::chrono::steady_clock::now();
    writer.write_complete.wait(
        writer_lock, [&writer] { return !writer.write_inflight; });
    const uint64_t wait_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - wait_begin).count());
    transfer.producer_write_reuse_wait_ns.fetch_add(
        wait_ns, std::memory_order_relaxed);
    if (writer.write_error) std::rethrow_exception(writer.write_error);
    return wait_ns;
}

// writer.mutex is held. Submit the prepared block to the database-owned route
// executor. At most one task per route worker may exist, bounding both device
// queue depth and executor queue/control memory without an independent knob.
static uint64_t SubmitBottomEpochDomainWriteLocked(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteDomainWriter& writer) {
    const BottomEpochPreparedWrite prepared =
        PrepareBottomEpochDomainWriteLocked(transfer, writer);
    const auto queue_wait_begin = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> admission_lock(
            transfer.producer_write_mutex);
        if (transfer.producer_write_task_limit == 0) std::abort();
        transfer.producer_write_available.wait(
            admission_lock, [&transfer] {
                return transfer.producer_write_tasks_inflight <
                    transfer.producer_write_task_limit;
            });
        ++transfer.producer_write_tasks_inflight;
        transfer.producer_write_tasks_peak = std::max(
            transfer.producer_write_tasks_peak,
            transfer.producer_write_tasks_inflight);
    }
    const uint64_t queue_wait_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - queue_wait_begin).count());
    transfer.producer_write_queue_wait_ns.fetch_add(
        queue_wait_ns, std::memory_order_relaxed);
    writer.write_block_bytes = prepared.block_bytes;
    writer.write_inflight = true;
    try {
        transfer.pipeline->Submit(
            transfer.batch, [&transfer, &writer] {
                // Submit's batch/queue mutex handoff publishes the writer
                // state. No producer can mutate this block until completion
                // clears write_inflight under writer.mutex.
                const BottomEpochPreparedWrite submitted_write{
                    writer.fill, writer.write_block_bytes};
                std::exception_ptr error;
                uint64_t file_offset = 0;
                uint64_t write_ns = 0;
                try {
                    const auto write_begin =
                        std::chrono::steady_clock::now();
                    file_offset = WriteBottomEpochScratchExact(
                        writer, submitted_write.block_bytes);
                    write_ns = static_cast<uint64_t>(
                        std::chrono::duration_cast<
                            std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() -
                            write_begin).count());
                } catch (...) {
                    error = std::current_exception();
                }
                {
                    std::lock_guard<std::mutex> writer_lock(writer.mutex);
                    if (!error) {
                        CompleteBottomEpochDomainWriteLocked(
                            transfer, writer, submitted_write, file_offset,
                            write_ns);
                    } else {
                        writer.write_error = error;
                        writer.write_block_bytes = 0;
                    }
                    writer.write_inflight = false;
                }
                writer.write_complete.notify_all();
                {
                    std::lock_guard<std::mutex> admission_lock(
                        transfer.producer_write_mutex);
                    if (transfer.producer_write_tasks_inflight == 0)
                        std::abort();
                    --transfer.producer_write_tasks_inflight;
                }
                transfer.producer_write_available.notify_one();
                if (error) std::rethrow_exception(error);
            });
        transfer.producer_write_tasks.fetch_add(
            1, std::memory_order_relaxed);
    } catch (...) {
        writer.write_inflight = false;
        writer.write_block_bytes = 0;
        {
            std::lock_guard<std::mutex> admission_lock(
                transfer.producer_write_mutex);
            if (transfer.producer_write_tasks_inflight == 0) std::abort();
            --transfer.producer_write_tasks_inflight;
        }
        transfer.producer_write_available.notify_one();
        writer.write_complete.notify_all();
        throw;
    }
    return queue_wait_ns;
}

static uint64_t BottomEpochProducerStagingBytes(
    uint64_t domain_count, size_t mask_bytes) {
    static_assert(kBottomEpochProducerStageRecords <= UINT16_MAX);
    const uint64_t record_bytes = sizeof(uint64_t) + mask_bytes;
    if (domain_count > UINT64_MAX / kBottomEpochProducerStageRecords)
        return UINT64_MAX;
    const uint64_t slots =
        domain_count * kBottomEpochProducerStageRecords;
    if (record_bytes != 0 && slots > UINT64_MAX / record_bytes)
        return UINT64_MAX;
    const uint64_t record_storage = slots * record_bytes;
    if (domain_count > UINT64_MAX / sizeof(uint16_t))
        return UINT64_MAX;
    const uint64_t fill_storage = domain_count * sizeof(uint16_t);
    return record_storage > UINT64_MAX - fill_storage
        ? UINT64_MAX : record_storage + fill_storage;
}

static void InitializeBottomEpochProducerStaging(
    const BottomEpochRouteTransfer& transfer,
    BottomEpochRouteProducerStaging& staging) {
    if (transfer.route_domain_count == 0 ||
        transfer.producer_staging_bytes_per_partition == 0) {
        std::abort();
    }
    const uint64_t slots =
        static_cast<uint64_t>(transfer.route_domain_count) *
        kBottomEpochProducerStageRecords;
    if (slots > SIZE_MAX ||
        slots > SIZE_MAX / transfer.mask_bytes ||
        BottomEpochProducerStagingBytes(
            transfer.route_domain_count, transfer.mask_bytes) !=
            transfer.producer_staging_bytes_per_partition) {
        std::abort();
    }
    staging.records_per_domain = kBottomEpochProducerStageRecords;
    staging.fills.assign(transfer.route_domain_count, 0);
    staging.hashes.resize(static_cast<size_t>(slots));
    staging.masks.resize(
        static_cast<size_t>(slots) * transfer.mask_bytes);
}

struct BottomEpochRouteAppendResult {
    size_t consumed = 0;
    uint64_t wait_ns = 0;
};

static BottomEpochRouteAppendResult AppendBottomEpochRouteBatch(
    BottomEpochRouteTransfer& transfer, size_t producer_partition,
    size_t domain, const uint64_t* hashes, const uint8_t* masks,
    size_t count, bool consume_all) {
    if (producer_partition >= transfer.producer_cohorts.size())
        std::abort();
    const size_t cohort_index =
        transfer.producer_cohorts[producer_partition];
    if (cohort_index >= transfer.cohorts.size()) std::abort();
    auto& cohort = transfer.cohorts[cohort_index];
    if (count == 0 || hashes == nullptr || masks == nullptr ||
        domain >= cohort.writer_count || !cohort.writers) {
        std::abort();
    }
    auto& writer = cohort.writers[domain];
    transfer.producer_lock_acquisitions.fetch_add(
        1, std::memory_order_relaxed);
    std::unique_lock<std::mutex> lock(writer.mutex, std::defer_lock);
    if (!lock.try_lock()) {
        const auto wait_begin = std::chrono::steady_clock::now();
        transfer.producer_lock_contended.fetch_add(
            1, std::memory_order_relaxed);
        lock.lock();
        transfer.producer_lock_wait_ns.fetch_add(
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_begin).count()),
            std::memory_order_relaxed);
    }
    if (writer.scratch == nullptr || writer.scratch->fd < 0 ||
        writer.records > UINT64_MAX - count) {
        std::abort();
    }
    uint64_t wait_ns = 0;
    size_t copied = 0;
    while (copied < count) {
        if (writer.write_inflight) {
            // The caller's per-domain stage is already charged and retains
            // any unconsumed suffix. During ordinary production, return that
            // suffix instead of synchronously waiting merely because this
            // batch crossed a direct-block boundary. A full stage (or final
            // producer drain) sets consume_all and applies real backpressure.
            if (!consume_all) break;
            const uint64_t reuse_wait_ns =
                WaitBottomEpochDomainWriteLocked(transfer, writer, lock);
            if (wait_ns > UINT64_MAX - reuse_wait_ns) std::abort();
            wait_ns += reuse_wait_ns;
        } else if (writer.write_error) {
            std::rethrow_exception(writer.write_error);
        }
        if (writer.fill >= transfer.producer_block_records)
            std::abort();
        const size_t available =
            transfer.producer_block_records - writer.fill;
        if (available == 0) std::abort();
        const size_t take = std::min(available, count - copied);
        uint8_t* hash_base =
            writer.block.data() + sizeof(RouteScratchBlockHeader);
        uint8_t* mask_base = hash_base +
            transfer.producer_block_records * sizeof(uint64_t);
        std::memcpy(
            hash_base + writer.fill * sizeof(uint64_t),
            hashes + copied, take * sizeof(uint64_t));
        std::memcpy(
            mask_base + writer.fill * transfer.mask_bytes,
            masks + copied * transfer.mask_bytes,
            take * transfer.mask_bytes);
        writer.fill += take;
        writer.records += take;
        copied += take;
        if (writer.fill == transfer.producer_block_records) {
            const uint64_t queue_wait_ns =
                SubmitBottomEpochDomainWriteLocked(transfer, writer);
            if (wait_ns > UINT64_MAX - queue_wait_ns) std::abort();
            wait_ns += queue_wait_ns;
            if (!consume_all) break;
        }
    }
    return {copied, wait_ns};
}

static uint64_t FlushBottomEpochProducerStagingDomain(
    BottomEpochRouteTransfer& transfer, size_t producer_partition,
    BottomEpochRouteProducerStaging& staging, size_t domain,
    bool consume_all) {
    if (domain >= staging.fills.size() ||
        staging.records_per_domain == 0) {
        std::abort();
    }
    size_t count = staging.fills[domain];
    if (count == 0) return 0;
    if (count > staging.records_per_domain ||
        domain > SIZE_MAX / staging.records_per_domain) {
        std::abort();
    }
    const size_t base = domain * staging.records_per_domain;
    const size_t mask_slots =
        staging.masks.size() / transfer.mask_bytes;
    if (base > staging.hashes.size() ||
        count > staging.hashes.size() - base ||
        base > SIZE_MAX / transfer.mask_bytes ||
        base > mask_slots || count > mask_slots - base) {
        std::abort();
    }
    uint64_t wait_ns = 0;
    do {
        const BottomEpochRouteAppendResult appended =
            AppendBottomEpochRouteBatch(
                transfer, producer_partition, domain,
                staging.hashes.data() + base,
                staging.masks.data() + base * transfer.mask_bytes,
                count, consume_all);
        if (appended.consumed > count ||
            wait_ns > UINT64_MAX - appended.wait_ns) {
            std::abort();
        }
        wait_ns += appended.wait_ns;
        if (appended.consumed != 0) {
            transfer.producer_stage_flushes.fetch_add(
                1, std::memory_order_relaxed);
            transfer.producer_stage_records.fetch_add(
                appended.consumed, std::memory_order_relaxed);
        }
        const size_t remaining = count - appended.consumed;
        if (remaining != 0 && appended.consumed != 0) {
            std::memmove(
                staging.hashes.data() + base,
                staging.hashes.data() + base + appended.consumed,
                remaining * sizeof(uint64_t));
            std::memmove(
                staging.masks.data() + base * transfer.mask_bytes,
                staging.masks.data() +
                    (base + appended.consumed) * transfer.mask_bytes,
                remaining * transfer.mask_bytes);
        }
        staging.fills[domain] = static_cast<uint16_t>(remaining);
        count = remaining;
        if (!consume_all) {
            if (remaining != 0) {
                transfer.producer_stage_deferred_flushes.fetch_add(
                    1, std::memory_order_relaxed);
                transfer.producer_stage_deferred_records.fetch_add(
                    remaining, std::memory_order_relaxed);
            }
            break;
        }
        if (count != 0 && appended.consumed == 0)
            std::abort();
    } while (count != 0);
    return wait_ns;
}

static uint64_t FlushBottomEpochProducerStaging(
    BottomEpochRouteTransfer& transfer, size_t producer_partition,
    BottomEpochRouteProducerStaging& staging) {
    uint64_t write_ns = 0;
    for (size_t domain = 0; domain < staging.fills.size(); ++domain) {
        const uint64_t domain_write_ns =
            FlushBottomEpochProducerStagingDomain(
                transfer, producer_partition, staging, domain,
                /*consume_all=*/true);
        if (write_ns > UINT64_MAX - domain_write_ns) std::abort();
        write_ns += domain_write_ns;
    }
    return write_ns;
}

static uint64_t StageBottomEpochRouteRecord(
    BottomEpochRouteTransfer& transfer, size_t producer_partition,
    BottomEpochRouteProducerStaging& staging, uint64_t hash,
    const std::vector<size_t>& matched_cursors,
    const std::vector<uint8_t>& routed_inputs, bool discard = false) {
    const size_t domain = transfer.domain_bits == 0
        ? 0
        : static_cast<size_t>(hash >> (64 - transfer.domain_bits));
    if (domain >= staging.fills.size() ||
        staging.records_per_domain == 0 ||
        staging.fills[domain] > staging.records_per_domain) {
        std::abort();
    }
    uint64_t wait_ns = 0;
    if (staging.fills[domain] == staging.records_per_domain) {
        transfer.producer_stage_backpressure_flushes.fetch_add(
            1, std::memory_order_relaxed);
        wait_ns = FlushBottomEpochProducerStagingDomain(
            transfer, producer_partition, staging, domain,
            /*consume_all=*/true);
        if (staging.fills[domain] != 0) std::abort();
    }
    const size_t slot =
        domain * staging.records_per_domain + staging.fills[domain];
    if (slot >= staging.hashes.size() ||
        slot > SIZE_MAX / transfer.mask_bytes ||
        slot >= staging.masks.size() / transfer.mask_bytes) {
        std::abort();
    }
    staging.hashes[slot] = hash;
    uint8_t* record_mask =
        staging.masks.data() + slot * transfer.mask_bytes;
    std::memset(record_mask, 0, transfer.mask_bytes);
    if (discard) {
        if (!transfer.has_discard_bit) std::abort();
        record_mask[transfer.input_values.size() / 8u] |=
            uint8_t{1} << (transfer.input_values.size() % 8u);
    }
    for (size_t cursor : matched_cursors) {
        if (cursor >= routed_inputs.size() || !routed_inputs[cursor])
            continue;
        const size_t byte = cursor / 8u;
        if (byte >= transfer.mask_bytes) std::abort();
        record_mask[byte] |= static_cast<uint8_t>(
            uint8_t{1} << (cursor % 8u));
    }
    ++staging.fills[domain];
    if (staging.fills[domain] == staging.records_per_domain) {
        const uint64_t flush_wait_ns =
            FlushBottomEpochProducerStagingDomain(
                transfer, producer_partition, staging, domain,
                /*consume_all=*/false);
        if (wait_ns > UINT64_MAX - flush_wait_ns) std::abort();
        wait_ns += flush_wait_ns;
    }
    return wait_ns;
}

// Execute exactly the slice whose memory was reserved before submission, then
// yield the executor lane. Normally a slice is one complete physical hash
// domain, so the corresponding TRL chunk is rebuilt once. A partial slice uses
// only capacity which no complete pending domain could consume.
static bool ExecuteBottomEpochRouteSlice(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteWork* work) {
    const bool stable_reuse = transfer.has_discard_bit || std::find(
        transfer.input_values.begin(), transfer.input_values.end(),
        transfer.output_value) != transfer.input_values.end();
    if (work->scratch == nullptr || work->scratch->fd < 0 ||
        work->next_extent == kNoBottomEpochRouteExtent ||
        work->remaining == 0)
        std::abort();
    if (work->completed_inserted_routes != 0 ||
        work->completed_deferred_routes != 0) {
        std::abort();
    }

    const size_t count = work->active_count;
    if (count == 0 || count > work->remaining) std::abort();
    const uint64_t memory_bytes = BottomEpochMemoryBytes(
        count, transfer.mask_bytes, stable_reuse,
        transfer.direct_read_bytes, work->map_transient_bytes);
    if (memory_bytes > UINT64_MAX - work->inner_plan.scratch_extra_bytes ||
        memory_bytes + work->inner_plan.scratch_extra_bytes >
            UINT64_MAX - work->inner_plan.map_extra_bytes ||
        memory_bytes + work->inner_plan.scratch_extra_bytes +
                work->inner_plan.map_extra_bytes != work->active_memory_bytes)
        std::abort();

    const auto alloc_begin = std::chrono::steady_clock::now();
    MmapLargeVector<uint64_t> hashes(
        count, MmapLargeAllocator<uint64_t>("axiom-compaction-work"));
    MmapLargeVector<uint8_t> masks(
        count * transfer.mask_bytes,
        MmapLargeAllocator<uint8_t>("axiom-compaction-work"));
    transfer.read_alloc_ns.fetch_add(
        static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - alloc_begin).count()),
        std::memory_order_relaxed);

    const size_t record_bytes = sizeof(uint64_t) + transfer.mask_bytes;
    uint32_t extent_index = work->next_extent;
    const auto read_begin = std::chrono::steady_clock::now();
    {
        // Borrow only unused space below this transfer's previous peak. The
        // base domain/route-debt reservation is unchanged. Every lane owns its
        // block until its read and copy finish; all children join before these
        // extra credits return or any route mutation can begin.
        struct ReadReservation {
            BottomEpochRouteTransfer& transfer;
            uint64_t bytes = 0;
            ~ReadReservation() {
                if (bytes == 0) return;
                std::lock_guard<std::mutex> lock(transfer.memory_mutex);
                if (transfer.memory_live_bytes < bytes) std::abort();
                transfer.memory_live_bytes -= bytes;
                transfer.pipeline->ReleaseRouteMemory(bytes, 0, 0);
            }
        } reservation{transfer};
        detail::RouteExtentReadPlan read_plan;
        {
            std::lock_guard<std::mutex> lock(transfer.memory_mutex);
            if (transfer.memory_live_bytes > transfer.memory_peak_bytes ||
                transfer.memory_peak_bytes > transfer.memory_limit_bytes)
                std::abort();
            // Prefer naturally concurrent whole domains when another one of
            // this size fits. Never wait on memory from an executor worker.
            if (transfer.memory_limit_bytes - transfer.memory_live_bytes <
                    work->active_memory_bytes) {
                read_plan = detail::PlanRouteExtentRead(
                    1u + (count - 1u) / transfer.producer_block_records,
                    transfer.direct_read_bytes, transfer.pipeline->worker_count(),
                    transfer.memory_peak_bytes - transfer.memory_live_bytes);
            }
            reservation.bytes = read_plan.extra_bytes;
            if (reservation.bytes > transfer.memory_peak_bytes - transfer.memory_live_bytes)
                std::abort();
            transfer.memory_live_bytes += reservation.bytes;
            if (reservation.bytes != 0)
                transfer.pipeline->AccountRouteMemory(reservation.bytes, 0, 0);
        }
        try {
            extent_index = detail::ReadRouteExtentChain(
                transfer.extents, transfer.extent_capacity, extent_index, count,
                read_plan.lanes,
                [&](size_t, auto& claim) {
                    try {
                        const auto block_alloc_begin = std::chrono::steady_clock::now();
                        DirectScratchBlock direct_block(transfer.direct_read_bytes);
                        transfer.read_alloc_ns.fetch_add(static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - block_alloc_begin).count()),
                            std::memory_order_relaxed);
                        while (auto job = claim()) {
                            const auto& extent = job->extent;
                            const size_t physical_bytes =
                                BottomEpochRouteExtentPhysicalBytes(
                                    extent.records, transfer.producer_block_records,
                                    transfer.direct_block_bytes, transfer.mask_bytes);
                            if (physical_bytes > transfer.direct_read_bytes ||
                                physical_bytes % kRouteScratchDirectAlignment != 0) {
                                std::abort();
                            }
                            const auto syscall_begin = std::chrono::steady_clock::now();
                            PreadDirectScratchExact(
                                transfer, work->scratch->fd, direct_block, physical_bytes,
                                extent.file_offset, "bottom-epoch route block");
                            transfer.pipeline->AccountScratchRead(physical_bytes);
                            transfer.read_syscall_ns.fetch_add(
                                static_cast<uint64_t>(
                                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() -
                                        syscall_begin).count()),
                                std::memory_order_relaxed);
                            transfer.read_ops.fetch_add(1, std::memory_order_relaxed);
                            transfer.read_bytes.fetch_add(
                                physical_bytes, std::memory_order_relaxed);

                            const size_t block_capacity = RouteScratchRecordCapacity(
                                physical_bytes, transfer.mask_bytes);
                            RouteScratchBlockHeader header;
                            std::memcpy(&header, direct_block.data(), sizeof(header));
                            if (block_capacity < extent.records ||
                                block_capacity > transfer.producer_block_records ||
                                header.magic != kRouteScratchBlockMagic ||
                                header.version != kRouteScratchBlockVersion ||
                                header.record_bytes != record_bytes ||
                                header.capacity != block_capacity ||
                                header.count != extent.records) {
                                throw std::runtime_error("invalid bottom-epoch route block");
                            }
                            const uint8_t* hash_base =
                                direct_block.data() + sizeof(RouteScratchBlockHeader);
                            const uint8_t* mask_base =
                                hash_base + block_capacity * sizeof(uint64_t);
                            const auto copy_begin = std::chrono::steady_clock::now();
                            std::memcpy(hashes.data() + job->output, hash_base,
                                        extent.records * sizeof(uint64_t));
                            std::memcpy(masks.data() + job->output * transfer.mask_bytes,
                                        mask_base, extent.records * transfer.mask_bytes);
                            transfer.read_copy_ns.fetch_add(
                                static_cast<uint64_t>(
                                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - copy_begin).count()),
                                std::memory_order_relaxed);
                        }
                    } catch (const detail::RouteExtentReadInvariant&) {
                        // Extent indices/counts are private producer invariants;
                        // preserve the former fail-fast policy for corrupt chains.
                        std::abort();
                    } catch (...) {
                        // No width-freeze or cursor lock is held. Publish failure
                        // before the cooperative join so sibling I/O can drain.
                        FailCompactionException(std::current_exception(),
                                                "compaction-route-scratch-read");
                    }
                },
                [&](size_t lanes, const auto& read_lane) {
                    transfer.pipeline->RunCooperatively(lanes, read_lane);
                });
        } catch (const detail::RouteExtentReadInvariant&) {
            std::abort();
        }
    }
    transfer.read_ns.fetch_add(
        static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - read_begin).count()),
        std::memory_order_relaxed);

    auto width_freeze = transfer.map->AcquireSweepWidthFreeze();
    // The parent's freeze and record storage outlive every child. Children
    // use their own RCU guards in the existing relocation kernel; none needs
    // a recursive acquisition of this shared width-freeze lock.
    size_t lanes = work->inner_plan.lanes;
    if (lanes > 1) {
        // A lazy successor's children still share their authoritative old
        // parent. Match admission's whole-parent ownership when subdividing.
        unsigned prefix_bits = transfer.map->MinChunkPrefixBitsWidthFrozen(
            {transfer.output_value}, true);
        if (!transfer.mutation_input_values.empty())
            prefix_bits = std::min(prefix_bits,
                transfer.map->MinChunkPrefixBitsWidthFrozen(
                    transfer.mutation_input_values, true));
        const unsigned extra_bits = prefix_bits > transfer.domain_bits
            ? std::min(8u, prefix_bits - transfer.domain_bits) : 0;
        lanes = std::min(lanes, size_t{1} << extra_bits);
    }
    std::atomic<uint64_t> inserted_routes{0};
    std::atomic<uint64_t> deferred_routes{0};
    auto relocate_range = [&](size_t begin, size_t end, unsigned known_prefix_bits) {
        const size_t range_count = end - begin;
        if (range_count == 0) return;
        TRLMap::PublishedRelocationStats stats;
        try {
            stats = transfer.map->RelocatePublishedHashBatchWidthFrozen(
                hashes.data() + begin, masks.data() + begin * transfer.mask_bytes,
                range_count, transfer.mask_bytes,
                transfer.output_value, transfer.input_values,
                transfer.deferred_source_level,
                /*packed_sources_only=*/true, known_prefix_bits, transfer.has_discard_bit);
        } catch (const IoShutdownError& failure) {
            // Publish the invocation's cause before RunCooperatively joins a
            // sibling that may retain an environmental-I/O retry. The map's
            // immutable owner is not necessarily this batch's owner.
            if (transfer.batch->retry_context != nullptr)
                transfer.batch->retry_context->BeginFailure(failure.code().value());
            throw;
        }
        transfer.batches.fetch_add(1, std::memory_order_relaxed);
        transfer.output_routes.fetch_add(range_count - stats.discarded_records,
                                          std::memory_order_relaxed);
        transfer.source_routes.fetch_add(stats.source_routes,
                                          std::memory_order_relaxed);
        transfer.inserted_routes.fetch_add(stats.inserted_routes,
                                            std::memory_order_relaxed);
        transfer.reused_routes.fetch_add(stats.reused_routes,
                                          std::memory_order_relaxed);
        transfer.refreshed_routes.fetch_add(stats.refreshed_routes,
                                             std::memory_order_relaxed);
        transfer.fused_routes.fetch_add(stats.fused_routes,
                                         std::memory_order_relaxed);
        transfer.removed_routes.fetch_add(stats.removed_routes,
                                           std::memory_order_relaxed);
        transfer.deferred_routes.fetch_add(stats.deferred_routes,
                                            std::memory_order_relaxed);
        inserted_routes.fetch_add(stats.inserted_routes, std::memory_order_relaxed);
        deferred_routes.fetch_add(stats.deferred_routes, std::memory_order_relaxed);
        transfer.sort_ns.fetch_add(stats.sort_ns, std::memory_order_relaxed);
        transfer.insert_ns.fetch_add(stats.insert_ns, std::memory_order_relaxed);
        transfer.fused_ns.fetch_add(stats.fused_ns, std::memory_order_relaxed);
        transfer.remove_ns.fetch_add(stats.remove_ns, std::memory_order_relaxed);
        transfer.insert_lock_acquisitions.fetch_add(
            stats.insert_locks.acquisitions, std::memory_order_relaxed);
        transfer.insert_lock_contended.fetch_add(
            stats.insert_locks.contended, std::memory_order_relaxed);
        transfer.insert_lock_wait_ns.fetch_add(
            stats.insert_locks.wait_ns, std::memory_order_relaxed);
        transfer.insert_lock_hold_ns.fetch_add(
            stats.insert_locks.hold_ns, std::memory_order_relaxed);
        transfer.insert_resident_entries_read.fetch_add(
            stats.insert_locks.resident_entries_read,
            std::memory_order_relaxed);
        transfer.insert_result_entries_written.fetch_add(
            stats.insert_locks.result_entries_written,
            std::memory_order_relaxed);
        transfer.insert_allocated_bytes.fetch_add(
            stats.insert_locks.allocated_bytes, std::memory_order_relaxed);
        transfer.insert_inplace_chunks.fetch_add(
            stats.insert_locks.inplace_chunks, std::memory_order_relaxed);
        transfer.insert_inplace_newcomers.fetch_add(
            stats.insert_locks.inplace_newcomers, std::memory_order_relaxed);
        transfer.insert_inplace_allocation_bytes_avoided.fetch_add(
            stats.insert_locks.inplace_allocation_bytes_avoided, std::memory_order_relaxed);
        transfer.insert_stream_chunks.fetch_add(
            stats.insert_locks.stream_chunks, std::memory_order_relaxed);
        transfer.fused_lock_acquisitions.fetch_add(
            stats.fused_locks.acquisitions, std::memory_order_relaxed);
        transfer.fused_lock_contended.fetch_add(
            stats.fused_locks.contended, std::memory_order_relaxed);
        transfer.fused_lock_wait_ns.fetch_add(
            stats.fused_locks.wait_ns, std::memory_order_relaxed);
        transfer.fused_lock_hold_ns.fetch_add(
            stats.fused_locks.hold_ns, std::memory_order_relaxed);
        transfer.fused_resident_entries_read.fetch_add(
            stats.fused_locks.resident_entries_read,
            std::memory_order_relaxed);
        transfer.fused_result_entries_written.fetch_add(
            stats.fused_locks.result_entries_written,
            std::memory_order_relaxed);
        transfer.fused_allocated_bytes.fetch_add(
            stats.fused_locks.allocated_bytes, std::memory_order_relaxed);
    };
    if (lanes == 1) {
        // Every extent loaded by this work item belongs to the same domain.
        relocate_range(0, count, transfer.domain_bits);
    } else {
        unsigned child_bits = 0;
        while ((size_t{1} << child_bits) < lanes) ++child_bits;
        const auto partition_begin = std::chrono::steady_clock::now();
        const auto boundaries = detail::PartitionPublishedRecordsInPlace(
            hashes.data(), masks.data(), count, transfer.mask_bytes,
            transfer.domain_bits, child_bits);
        transfer.inner_partition_ns.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - partition_begin).count()),
            std::memory_order_relaxed);
        transfer.inner_parallel_domains.fetch_add(1, std::memory_order_relaxed);
        transfer.inner_tasks.fetch_add(lanes, std::memory_order_relaxed);
        uint64_t peak = transfer.inner_peak_lanes.load(std::memory_order_relaxed);
        while (lanes > peak && !transfer.inner_peak_lanes.compare_exchange_weak(
                   peak, lanes, std::memory_order_relaxed)) {}
        transfer.pipeline->RunCooperatively(lanes, [&](size_t ordinal) {
            relocate_range(boundaries[ordinal], boundaries[ordinal + 1],
                           transfer.domain_bits + child_bits);
        });
    }
    work->completed_inserted_routes = inserted_routes.load(std::memory_order_relaxed);
    work->completed_deferred_routes = deferred_routes.load(std::memory_order_relaxed);

    // The extent cursor becomes visible only after the complete relocation
    // commits. A failed batch therefore leaves the journal replayable from its
    // prior block boundary.
    work->next_extent = extent_index;
    if (work->remaining < count) std::abort();
    work->remaining -= count;
    if ((work->remaining == 0) !=
        (work->next_extent == kNoBottomEpochRouteExtent)) {
        std::abort();
    }
    return work->remaining == 0;
}

static void CleanupBottomEpochRouteWork(
    BottomEpochRouteTransfer&,
    BottomEpochRouteWork*) {
    // The shared scratch container is reclaimed once every task in the batch
    // has joined. Individual domains do not own filesystem objects.
}

// Return the largest prefix no greater than maximum_records which ends at an
// actual direct-I/O extent boundary. A route slice may never split a coupled
// hash/provenance block.
static size_t BottomEpochBlockAlignedCount(
    const BottomEpochRouteTransfer& transfer,
    const BottomEpochRouteWork& work, size_t maximum_records) {
    if (maximum_records == 0) return 0;
    uint64_t total = 0;
    uint32_t extent_index = work.next_extent;
    while (extent_index != kNoBottomEpochRouteExtent) {
        if (extent_index >= transfer.extent_capacity ||
            transfer.extents == nullptr) {
            std::abort();
        }
        const BottomEpochRouteExtent& extent =
            transfer.extents[extent_index];
        if (extent.records == 0) std::abort();
        if (extent.records >
            static_cast<uint64_t>(maximum_records) - total) {
            break;
        }
        total += extent.records;
        if (total == maximum_records) break;
        extent_index = extent.next;
    }
    return static_cast<size_t>(total);
}

// All functions below require domain_mutex. Memory is reserved before a task
// enters the shared executor, so no executor thread can park on this
// transfer's private memory gate. Normally the reservation covers one entire
// physical hash domain. byte_limit is an exact share of the still-free gate
// needed to reach the hardware-derived route concurrency. A domain no larger
// than that share remains whole; only a larger domain is split, and only at a
// producer-block boundary.
static bool PrepareBottomEpochRouteSliceLocked(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteWork* work,
    uint64_t byte_limit) {
    if (work->next_extent == kNoBottomEpochRouteExtent ||
        work->remaining == 0 ||
        work->active_count != 0 || work->active_memory_bytes != 0)
        std::abort();
    const bool stable_reuse = transfer.has_discard_bit || std::find(
        transfer.input_values.begin(), transfer.input_values.end(),
        transfer.output_value) != transfer.input_values.end();
    size_t count = static_cast<size_t>(std::min<uint64_t>(
        work->remaining, static_cast<uint64_t>(SIZE_MAX)));
    uint64_t bytes = BottomEpochMemoryBytes(
        count, transfer.mask_bytes, stable_reuse,
        transfer.direct_read_bytes, work->map_transient_bytes);
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (transfer.memory_live_bytes > transfer.memory_limit_bytes)
            std::abort();
        const uint64_t available =
            transfer.memory_limit_bytes - transfer.memory_live_bytes;
        if (byte_limit == 0 || byte_limit > available)
            byte_limit = available;
        if (bytes > byte_limit) {
            if (!work->memory_waiting) {
                work->memory_waiting = true;
                work->memory_wait_begin = std::chrono::steady_clock::now();
                transfer.memory_deferrals.fetch_add(
                    1, std::memory_order_relaxed);
            }
            count = BottomEpochBatchCount(
                transfer, work->remaining, byte_limit,
                work->map_transient_bytes);
            // Every producer block is atomic on disk. A yielded domain may
            // end only between complete blocks, never between coupled hashes
            // and provenance masks.
            if (work->remaining > count)
                count = BottomEpochBlockAlignedCount(
                    transfer, *work, count);
            if (count == 0) return false;
            bytes = BottomEpochMemoryBytes(
                count, transfer.mask_bytes, stable_reuse,
                transfer.direct_read_bytes, work->map_transient_bytes);
            if (bytes == 0 || bytes > byte_limit) return false;
        }
        if (bytes == 0 || bytes > transfer.memory_limit_bytes)
            std::abort();
        if (transfer.inner_parallel_enabled && count == work->remaining) {
            work->inner_plan = PlanExternalRouteInnerParallel(
                bytes, byte_limit, work->map_transient_bytes, count,
                transfer.mask_bytes, transfer.producer_block_records,
                transfer.domain_bits, transfer.mutation_chunk_prefix_bits,
                transfer.pipeline->worker_count());
            bytes += work->inner_plan.scratch_extra_bytes +
                work->inner_plan.map_extra_bytes;
        }
        // A caller may hold part of the free gate aside for another domain.
        // Inner work must respect that narrower admission allowance too.
        if (bytes > byte_limit || bytes > available) std::abort();
        transfer.memory_live_bytes += bytes;
        transfer.memory_peak_bytes = std::max(
            transfer.memory_peak_bytes, transfer.memory_live_bytes);
        const uint64_t map_bytes = work->map_transient_bytes +
            work->inner_plan.map_extra_bytes;
        if (bytes < map_bytes) std::abort();
        transfer.pipeline->AccountRouteMemory(
            bytes - map_bytes, 0, map_bytes);
    }
    if (work->memory_waiting) {
        transfer.memory_wait_ns.fetch_add(
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() -
                    work->memory_wait_begin).count()),
            std::memory_order_relaxed);
        work->memory_waiting = false;
    }
    if (count < work->remaining) {
        transfer.partial_slices.fetch_add(1, std::memory_order_relaxed);
        transfer.adaptive_slices.fetch_add(1, std::memory_order_relaxed);
    } else {
        transfer.whole_slices.fetch_add(1, std::memory_order_relaxed);
    }
    work->active_count = count;
    work->active_memory_bytes = bytes;
    return true;
}

static void ReleaseBottomEpochRouteMemoryLocked(
    BottomEpochRouteTransfer& transfer,
    BottomEpochRouteWork* work) {
    if (work->active_count == 0 || work->active_memory_bytes == 0)
        std::abort();
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (transfer.memory_live_bytes < work->active_memory_bytes)
            std::abort();
        transfer.memory_live_bytes -= work->active_memory_bytes;
        const uint64_t map_bytes = work->map_transient_bytes +
            work->inner_plan.map_extra_bytes;
        if (work->active_memory_bytes < map_bytes)
            std::abort();
        transfer.pipeline->ReleaseRouteMemory(
            work->active_memory_bytes - map_bytes, 0, map_bytes);
    }
    work->active_count = 0;
    work->active_memory_bytes = 0;
    work->inner_plan = ExternalRouteInnerPlan{};
}

// domain_mutex is held. Destination credit is reserved before the first route
// from a domain can be inserted and remains charged while any source route in
// that domain is still authoritative. It shares memory_live_bytes with the
// producer/consumer workspace, making the one-bit allowance a single cap
// instead of two unrelated caps with the same name.
static bool AdmitBottomEpochDomainLocked(
    BottomEpochRouteTransfer& transfer, size_t domain,
    uint64_t minimum_workspace_bytes) {
    if (domain >= transfer.domains.size()) std::abort();
    auto& state = transfer.domains[domain];
    if (state.active || state.admitted || state.mutation_complete ||
        state.retired || state.pending == nullptr ||
        state.journal_routes == 0 ||
        state.debt_reserved_bytes != 0) {
        std::abort();
    }
    const uint64_t debt = RouteDestinationDebtUpperBound(
        state.journal_routes, transfer.destination_bits_per_entry,
        transfer.destination_chunks_per_domain);
    if (debt == UINT64_MAX || debt > transfer.memory_limit_bytes ||
        minimum_workspace_bytes > transfer.memory_limit_bytes - debt) {
        return false;
    }
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (transfer.memory_live_bytes > transfer.memory_limit_bytes)
            std::abort();
        const uint64_t available =
            transfer.memory_limit_bytes - transfer.memory_live_bytes;
        if (debt > available || minimum_workspace_bytes > available - debt)
            return false;
        transfer.memory_live_bytes += debt;
        transfer.memory_peak_bytes = std::max(
            transfer.memory_peak_bytes, transfer.memory_live_bytes);
        transfer.map_debt_live_bytes += debt;
        transfer.map_debt_peak_bytes = std::max(
            transfer.map_debt_peak_bytes, transfer.map_debt_live_bytes);
        transfer.pipeline->AccountRouteMemory(0, debt, 0);
    }
    state.admitted = true;
    state.debt_reserved_bytes = debt;
    ++transfer.admitted_domains;
    transfer.peak_admitted_domains = std::max(
        transfer.peak_admitted_domains, transfer.admitted_domains);
    return true;
}

// domain_mutex is held. Credit may be returned only after the source clear has
// completed; returning it when insertion finishes recreates the original
// unbounded duplicate-route bug.
static void ReleaseBottomEpochDomainDebtLocked(
    BottomEpochRouteTransfer& transfer, size_t domain) {
    if (domain >= transfer.domains.size()) std::abort();
    auto& state = transfer.domains[domain];
    if (!state.admitted || state.debt_reserved_bytes == 0 ||
        transfer.admitted_domains == 0) {
        std::abort();
    }
    const uint64_t debt = state.debt_reserved_bytes;
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (transfer.memory_live_bytes < debt ||
            transfer.map_debt_live_bytes < debt) {
            std::abort();
        }
        transfer.memory_live_bytes -= debt;
        transfer.map_debt_live_bytes -= debt;
        transfer.pipeline->ReleaseRouteMemory(0, debt, 0);
    }
    state.debt_reserved_bytes = 0;
    state.admitted = false;
    --transfer.admitted_domains;
}

static void ScheduleBottomEpochRoutesLocked(
    BottomEpochRouteTransfer& transfer);

// domain_mutex is held. Mutation domains follow the destination geometry;
// source retirement domains follow the independently coarser source geometry.
// A source range is cleared only after every mutation child covering it has
// committed. This preserves exact source population checks without forcing
// destination work to serialize at the source chunk width.
static void SubmitBottomEpochDomainRetirementLocked(
    BottomEpochRouteTransfer& transfer, size_t retirement_domain) {
    if (retirement_domain >= transfer.retirement_domains.size() ||
        transfer.route_domains_per_retirement_domain == 0 ||
        transfer.next_cohort_to_release != transfer.cohorts.size() ||
        transfer.source_retirement_epoch == nullptr) {
        std::abort();
    }
    auto& retirement = transfer.retirement_domains[retirement_domain];
    if (retirement.active || retirement.submitted || retirement.retired) {
        std::abort();
    }
    const size_t child_begin = retirement_domain *
        transfer.route_domains_per_retirement_domain;
    const size_t child_end = child_begin +
        transfer.route_domains_per_retirement_domain;
    if (child_begin >= child_end || child_end > transfer.domains.size())
        std::abort();
    uint64_t expected_routes = 0;
    uint64_t transient_routes = 0;
    for (size_t child = child_begin; child < child_end; ++child) {
        const auto& state = transfer.domains[child];
        if (state.active || !state.mutation_complete || state.retired ||
            state.pending != nullptr ||
            ((state.journal_routes != 0) != state.admitted) ||
            (state.admitted && state.debt_reserved_bytes == 0) ||
            state.deferred_routes > UINT64_MAX - expected_routes ||
            state.inserted_routes > UINT64_MAX - transient_routes) {
            std::abort();
        }
        expected_routes += state.deferred_routes;
        transient_routes += state.inserted_routes;
    }
    if (transient_routes > expected_routes) std::abort();

    retirement.active = true;
    retirement.submitted = true;
    if (transfer.active_retirements == 0 &&
        transfer.retired_domains.load(std::memory_order_relaxed) == 0) {
        transfer.retirement_begin = std::chrono::steady_clock::now();
    }
    ++transfer.active_retirements;
    transfer.peak_active_retirements = std::max(
        transfer.peak_active_retirements, transfer.active_retirements);
    SampleBottomEpochActivityLocked(transfer);
    ++transfer.active_tasks;
    transfer.peak_active_tasks = std::max(
        transfer.peak_active_tasks, transfer.active_tasks);
    try {
        transfer.pipeline->Submit(
            transfer.batch,
            [&transfer, retirement_domain, child_begin, child_end,
             expected_routes, transient_routes] {
                uint64_t retired = 0;
                uint64_t retirement_ns = 0;
                std::exception_ptr error;
                bool terminal_failure = false;
                try {
                    const auto retirement_begin =
                        std::chrono::steady_clock::now();
                    retired =
                        transfer.map->RetirePublishedRouteSourceDomain(
                            *transfer.source_retirement_epoch,
                            transfer.retirement_domain_bits,
                            retirement_domain, expected_routes,
                            transient_routes);
                    static std::atomic<long> crash_countdown{[] {
                        const char* value = std::getenv(
                            "AXIOM_CRASH_AFTER_BOTTOM_SOURCE_DOMAIN_RETIREMENTS");
                        return value != nullptr
                            ? std::max<long>(
                                  0, std::strtol(value, nullptr, 10))
                            : 0;
                    }()};
                    long remaining =
                        crash_countdown.load(std::memory_order_relaxed);
                    while (remaining > 0 &&
                           !crash_countdown.compare_exchange_weak(
                               remaining, remaining - 1,
                               std::memory_order_acq_rel,
                               std::memory_order_relaxed)) {}
                    if (remaining == 1) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                            log
                                << "[tiering] injected crash after volatile "
                                   "source-domain retirement domain="
                                << retirement_domain
                                << " retired-routes=" << retired
                                << std::endl;
                        });
                        _exit(86);
                    }
                    retirement_ns = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() -
                            retirement_begin).count());
                } catch (const IoShutdownError& failure) {
                    // The map can have a different explicit owner from a
                    // direct CompactRuns invocation. Publish to the batch's
                    // owner before acquiring domain_mutex or joining work.
                    if (transfer.batch->retry_context != nullptr)
                        transfer.batch->retry_context->BeginFailure(
                            failure.code().value());
                    terminal_failure = true;
                    error = std::current_exception();
                } catch (...) {
                    error = std::current_exception();
                }
                {
                    std::lock_guard<std::mutex> lock(
                        transfer.domain_mutex);
                    if (terminal_failure)
                        transfer.terminal_retirement_failure = true;
                    auto& completed =
                        transfer.retirement_domains[retirement_domain];
                    if (!completed.active || !completed.submitted ||
                        completed.retired || transfer.active_tasks == 0 ||
                        transfer.active_retirements == 0 ||
                        child_end > transfer.domains.size()) std::abort();
                    completed.active = false;
                    completed.submitted = false;
                    --transfer.active_retirements;
                    SampleBottomEpochActivityLocked(transfer);
                    --transfer.active_tasks;
                    if (!error) {
                        if (retired != expected_routes) std::abort();
                        uint64_t child_expected = 0;
                        uint64_t child_transient = 0;
                        for (size_t child = child_begin;
                             child < child_end; ++child) {
                            auto& state = transfer.domains[child];
                            if (state.active || !state.mutation_complete ||
                                state.retired || state.pending != nullptr ||
                                state.deferred_routes >
                                    UINT64_MAX - child_expected ||
                                state.inserted_routes >
                                    UINT64_MAX - child_transient) {
                                std::abort();
                            }
                            child_expected += state.deferred_routes;
                            child_transient += state.inserted_routes;
                            if (state.admitted) {
                                ReleaseBottomEpochDomainDebtLocked(
                                    transfer, child);
                            }
                            state.retired = true;
                        }
                        if (child_expected != expected_routes ||
                            child_transient != transient_routes) {
                            std::abort();
                        }
                        completed.retired = true;
                        transfer.retired_routes.fetch_add(
                            retired, std::memory_order_relaxed);
                        transfer.retired_domains.fetch_add(
                            1, std::memory_order_relaxed);
                        transfer.retirement_ns.fetch_add(
                            retirement_ns, std::memory_order_relaxed);
                        // Submit every newly eligible successor before this
                        // task returns so the shared batch cannot expose a
                        // false zero between domain generations.
                        ScheduleBottomEpochRoutesLocked(transfer);
                    }
                }
                if (error) std::rethrow_exception(error);
            });
    } catch (...) {
        retirement.active = false;
        retirement.submitted = false;
        if (transfer.active_retirements == 0) std::abort();
        --transfer.active_retirements;
        if (transfer.active_tasks == 0) std::abort();
        SampleBottomEpochActivityLocked(transfer);
        --transfer.active_tasks;
        throw;
    }
}

static void SubmitPreparedBottomEpochRouteLocked(
    BottomEpochRouteTransfer& transfer, size_t domain,
    BottomEpochRouteWork* work) {
    auto& domain_queue = transfer.domains[domain];
    if (domain_queue.active || !domain_queue.admitted ||
        domain_queue.debt_reserved_bytes == 0 || work->active_count == 0 ||
        work->active_memory_bytes == 0)
        std::abort();
    domain_queue.active = true;
    SampleBottomEpochActivityLocked(transfer);
    ++transfer.active_tasks;
    transfer.peak_active_tasks = std::max(
        transfer.peak_active_tasks, transfer.active_tasks);
    transfer.tasks.fetch_add(1, std::memory_order_relaxed);
    try {
        transfer.pipeline->Submit(transfer.batch, [&transfer, work, domain] {
            bool complete = false;
            bool terminal_failure = false;
            std::exception_ptr error;
            try {
                complete = ExecuteBottomEpochRouteSlice(transfer, work);
            } catch (const IoShutdownError& failure) {
                if (transfer.batch->retry_context != nullptr)
                    transfer.batch->retry_context->BeginFailure(failure.code().value());
                terminal_failure = true;
                error = std::current_exception();
                CleanupBottomEpochRouteWork(transfer, work);
            } catch (...) {
                error = std::current_exception();
                CleanupBottomEpochRouteWork(transfer, work);
            }
            {
                std::lock_guard<std::mutex> lock(transfer.domain_mutex);
                if (terminal_failure)
                    transfer.terminal_retirement_failure = true;
                auto& completed_domain = transfer.domains[domain];
                if (!completed_domain.active || transfer.active_tasks == 0)
                    std::abort();
                completed_domain.active = false;
                SampleBottomEpochActivityLocked(transfer);
                --transfer.active_tasks;
                ReleaseBottomEpochRouteMemoryLocked(transfer, work);
                if (error) {
                    if (completed_domain.pending != nullptr)
                        CleanupBottomEpochRouteWork(
                            transfer, completed_domain.pending);
                    completed_domain.pending = nullptr;
                } else {
                    if (completed_domain.inserted_routes >
                            UINT64_MAX - work->completed_inserted_routes ||
                        completed_domain.deferred_routes >
                            UINT64_MAX - work->completed_deferred_routes) {
                        std::abort();
                    }
                    completed_domain.inserted_routes +=
                        work->completed_inserted_routes;
                    completed_domain.deferred_routes +=
                        work->completed_deferred_routes;
                    work->completed_inserted_routes = 0;
                    work->completed_deferred_routes = 0;
                    if (!completed_domain.admitted ||
                        completed_domain.inserted_routes >
                            completed_domain.journal_routes ||
                        RouteDestinationDebtUpperBound(
                            completed_domain.inserted_routes,
                            transfer.destination_bits_per_entry,
                            transfer.destination_chunks_per_domain) >
                            completed_domain.debt_reserved_bytes) {
                        std::abort();
                    }
                    if (!complete) {
                        if (completed_domain.pending != nullptr) std::abort();
                        completed_domain.pending = work;
                    } else {
                        completed_domain.mutation_complete = true;
                    }
                }
                // Submit every newly memory-admissible successor before this
                // task returns, so outstanding cannot reach zero while the
                // transfer still owns runnable work.
                ScheduleBottomEpochRoutesLocked(transfer);
            }
            if (error) std::rethrow_exception(error);
        });
    } catch (...) {
        domain_queue.active = false;
        if (transfer.active_tasks == 0) std::abort();
        SampleBottomEpochActivityLocked(transfer);
        --transfer.active_tasks;
        ReleaseBottomEpochRouteMemoryLocked(transfer, work);
        if (domain_queue.pending != nullptr) std::abort();
        domain_queue.pending = work;
        throw;
    }
}

static void ScheduleBottomEpochRoutesLocked(
    BottomEpochRouteTransfer& transfer) {
    // A failed domain must never become eligible again when its callback
    // clears active/submitted. Already accepted callbacks still settle their
    // own exact counters; failed and pending debt survives terminal teardown.
    if (transfer.terminal_retirement_failure ||
        (transfer.batch->retry_context != nullptr &&
         transfer.batch->retry_context->terminal_routing_stop())) return;
    const size_t domain_count = transfer.domains.size();
    if (domain_count == 0) std::abort();
    const size_t task_limit = transfer.pipeline->worker_count();
    const bool stable_reuse = transfer.has_discard_bit || std::find(
        transfer.input_values.begin(), transfer.input_values.end(),
        transfer.output_value) != transfer.input_values.end();
    const uint64_t minimum_lane_bytes = BottomEpochMemoryBytes(
        transfer.producer_block_records, transfer.mask_bytes, stable_reuse,
        transfer.direct_read_bytes,
        transfer.map_transient_reserve_peak_bytes);
    const size_t memory_lane_limit = minimum_lane_bytes == 0
        ? 1 : static_cast<size_t>(std::max<uint64_t>(
            1, transfer.memory_limit_bytes / minimum_lane_bytes));
    // Every transfer may use every shared route worker that can hold at least
    // one indivisible producer block. Actual concurrency is chosen below from
    // complete-domain footprints. Splitting a domain merely to fill all
    // hardware lanes is forbidden: every split revisits the same destination
    // chunks and can turn a bounded net route debt into allocator-sized
    // rebuild churn.
    const size_t target_tasks = std::min(task_limit, memory_lane_limit);
    uint64_t target_peak = transfer.target_tasks_peak.load(
        std::memory_order_relaxed);
    while (target_tasks > target_peak &&
           !transfer.target_tasks_peak.compare_exchange_weak(
               target_peak, target_tasks, std::memory_order_relaxed)) {}

    // A domain is not closed until every producer cohort has published its
    // journal. Consuming an early cohort makes destination routes resident but
    // leaves retirement unsafe, which is exactly how the old breadth-first
    // scheduler accumulated an epoch-sized duplicate population.
    if (transfer.next_cohort_to_release != transfer.cohorts.size()) return;

    auto submit_retirement = [&](bool debt_only) {
        const size_t retirement_count =
            transfer.retirement_domains.size();
        for (size_t offset = 0; offset < retirement_count; ++offset) {
            const size_t retirement_domain =
                (transfer.next_schedule_retirement_domain + offset) %
                retirement_count;
            const auto& retirement =
                transfer.retirement_domains[retirement_domain];
            if (retirement.active || retirement.submitted ||
                retirement.retired) {
                continue;
            }
            const size_t child_begin = retirement_domain *
                transfer.route_domains_per_retirement_domain;
            const size_t child_end = child_begin +
                transfer.route_domains_per_retirement_domain;
            if (child_begin >= child_end || child_end > domain_count)
                std::abort();
            bool ready = true;
            bool has_debt = false;
            for (size_t child = child_begin; child < child_end; ++child) {
                const auto& state = transfer.domains[child];
                if (state.active || !state.mutation_complete ||
                    state.retired || state.pending != nullptr) {
                    ready = false;
                    break;
                }
                has_debt = has_debt || state.admitted;
            }
            if (!ready || (debt_only && !has_debt)) continue;
            transfer.next_schedule_retirement_domain =
                (retirement_domain + 1) % retirement_count;
            SubmitBottomEpochDomainRetirementLocked(
                transfer, retirement_domain);
            return true;
        }
        return false;
    };
    auto retirement_group_has_admitted_child = [&](size_t domain) {
        const size_t retirement_domain = domain /
            transfer.route_domains_per_retirement_domain;
        const size_t child_begin = retirement_domain *
            transfer.route_domains_per_retirement_domain;
        const size_t child_end = child_begin +
            transfer.route_domains_per_retirement_domain;
        if (child_end > domain_count) std::abort();
        for (size_t child = child_begin; child < child_end; ++child) {
            if (transfer.domains[child].admitted) return true;
        }
        return false;
    };
    auto has_open_group_with_pending_child = [&] {
        for (size_t retirement_domain = 0;
             retirement_domain < transfer.retirement_domains.size();
             ++retirement_domain) {
            const size_t child_begin = retirement_domain *
                transfer.route_domains_per_retirement_domain;
            const size_t child_end = child_begin +
                transfer.route_domains_per_retirement_domain;
            if (child_end > domain_count) std::abort();
            bool open = false;
            bool pending = false;
            for (size_t child = child_begin; child < child_end; ++child) {
                const auto& state = transfer.domains[child];
                open = open || state.admitted;
                pending = pending ||
                    (!state.admitted && !state.mutation_complete &&
                     state.pending != nullptr);
            }
            if (open && pending) return true;
        }
        return false;
    };

    while (transfer.active_tasks < task_limit) {
        // A drained admitted domain is the highest-priority work in the epoch:
        // retirement releases both its source buffers and its held destination
        // credit. No virgin domain is admitted ahead of it.
        if (submit_retirement(/*debt_only=*/true)) continue;

        uint64_t available = 0;
        {
            std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
            if (transfer.memory_live_bytes > transfer.memory_limit_bytes)
                std::abort();
            available = transfer.memory_limit_bytes -
                transfer.memory_live_bytes;
        }
        bool submitted = false;

        // Finish a complete already-admitted domain whenever its entire
        // remaining journal fits the currently free gate. It is deliberately
        // allowed to consume more than an equal worker share: source retirement
        // will return both its held destination credit and source storage, while
        // slicing it would repeatedly allocate successively larger versions of
        // the same destination chunks.
        for (size_t offset = 0; offset < domain_count; ++offset) {
            const size_t domain =
                (transfer.next_schedule_domain + offset) % domain_count;
            auto& domain_queue = transfer.domains[domain];
            if (domain_queue.active || !domain_queue.admitted ||
                domain_queue.pending == nullptr)
                continue;
            auto work = domain_queue.pending;
            const uint64_t whole_bytes = BottomEpochMemoryBytes(
                static_cast<size_t>(std::min<uint64_t>(
                    work->remaining, static_cast<uint64_t>(SIZE_MAX))),
                transfer.mask_bytes, stable_reuse,
                transfer.direct_read_bytes, work->map_transient_bytes);
            if (whole_bytes > available ||
                !PrepareBottomEpochRouteSliceLocked(
                    transfer, work,
                    transfer.inner_parallel_enabled ? available : whole_bytes))
                continue;
            domain_queue.pending = nullptr;
            transfer.next_schedule_domain = (domain + 1) % domain_count;
            SubmitPreparedBottomEpochRouteLocked(transfer, domain, work);
            submitted = true;
            break;
        }
        if (submitted) continue;

        // Admit a virgin domain only when its debt and complete consumer
        // workspace fit together right now, then submit it immediately. This
        // prevents idle admitted domains from consuming the credit which would
        // have let an active domain remain whole.
        // Finish an already-open source range before opening another one.
        // Finer destination tasks may share one source chunk; keeping those
        // siblings adjacent prevents their held destination debt from being
        // stranded across the entire epoch before the parent can retire.
        const unsigned virgin_passes =
            has_open_group_with_pending_child() ? 1u : 2u;
        for (unsigned open_group_pass = 0;
             open_group_pass < virgin_passes && !submitted;
             ++open_group_pass) {
            const bool require_open_group = open_group_pass == 0;
            for (size_t offset = 0; offset < domain_count; ++offset) {
                const size_t domain =
                    (transfer.next_schedule_domain + offset) % domain_count;
                auto& state = transfer.domains[domain];
                if (state.active || state.admitted || state.retired ||
                    state.mutation_complete || state.pending == nullptr ||
                    (require_open_group &&
                     !retirement_group_has_admitted_child(domain))) {
                    continue;
                }
                auto work = state.pending;
                const uint64_t whole_bytes = BottomEpochMemoryBytes(
                    static_cast<size_t>(std::min<uint64_t>(
                        work->remaining, static_cast<uint64_t>(SIZE_MAX))),
                    transfer.mask_bytes, stable_reuse,
                    transfer.direct_read_bytes, work->map_transient_bytes);
                if (whole_bytes == UINT64_MAX ||
                    !AdmitBottomEpochDomainLocked(
                        transfer, domain, whole_bytes)) {
                    continue;
                }
                // Debt is already reserved. A whole domain may borrow the
                // remaining free gate for bounded child scratch/replacement
                // overlap; zero requests that freshly measured allowance.
                // Passing its serial footprint would disable every child.
                if (!PrepareBottomEpochRouteSliceLocked(
                        transfer, work,
                        transfer.inner_parallel_enabled ? 0 : whole_bytes)) {
                    std::abort();
                }
                state.pending = nullptr;
                transfer.next_schedule_domain =
                    (domain + 1) % domain_count;
                SubmitPreparedBottomEpochRouteLocked(
                    transfer, domain, work);
                submitted = true;
                break;
            }
        }
        if (submitted) continue;

        // Journal-empty domains still require the same exact source-population
        // proof, but they carry no destination debt. Run those checks only when
        // no completed debt-bearing domain is waiting for the retirement slot.
        if (submit_retirement(/*debt_only=*/false)) continue;

        // If any submitted whole-domain mutation or retirement can free
        // credit, wait for it. Fragmenting another domain in the meantime is
        // exactly the rebuild amplification this scheduler exists to avoid.
        if (transfer.active_tasks != 0) break;

        // Only a domain whose complete workspace cannot fit the *entire* gate
        // may be split. Keep that one domain as the sole debt owner and give
        // each slice all remaining workspace, so the number of rebuild passes
        // is the minimum imposed by the hard cap.
        for (size_t offset = 0; offset < domain_count; ++offset) {
            const size_t domain =
                (transfer.next_schedule_domain + offset) % domain_count;
            auto& state = transfer.domains[domain];
            if (state.active || !state.admitted || state.pending == nullptr)
                continue;
            auto work = state.pending;
            if (!PrepareBottomEpochRouteSliceLocked(
                    transfer, work, available)) {
                continue;
            }
            state.pending = nullptr;
            transfer.next_schedule_domain = (domain + 1) % domain_count;
            SubmitPreparedBottomEpochRouteLocked(transfer, domain, work);
            submitted = true;
            break;
        }
        if (submitted) continue;

        // A finer destination radix may leave several mutation children under
        // one source chunk. If an unusually skewed sibling cannot fit whole,
        // admit a single maximal block-aligned slice from that same open
        // source group before considering any unrelated domain.
        if (has_open_group_with_pending_child()) {
            for (size_t offset = 0; offset < domain_count; ++offset) {
                const size_t domain =
                    (transfer.next_schedule_domain + offset) % domain_count;
                auto& state = transfer.domains[domain];
                if (state.active || state.admitted || state.retired ||
                    state.mutation_complete || state.pending == nullptr ||
                    !retirement_group_has_admitted_child(domain)) {
                    continue;
                }
                if (!AdmitBottomEpochDomainLocked(
                        transfer, domain, minimum_lane_bytes)) {
                    continue;
                }
                uint64_t partial_limit = 0;
                {
                    std::lock_guard<std::mutex> memory_lock(
                        transfer.memory_mutex);
                    if (transfer.memory_live_bytes >
                        transfer.memory_limit_bytes) {
                        std::abort();
                    }
                    partial_limit = transfer.memory_limit_bytes -
                        transfer.memory_live_bytes;
                }
                auto work = state.pending;
                if (!PrepareBottomEpochRouteSliceLocked(
                        transfer, work, partial_limit)) {
                    std::abort();
                }
                state.pending = nullptr;
                transfer.next_schedule_domain =
                    (domain + 1) % domain_count;
                SubmitPreparedBottomEpochRouteLocked(
                    transfer, domain, work);
                submitted = true;
                break;
            }
        }
        if (submitted) continue;

        if (transfer.admitted_domains == 0) {
            for (size_t offset = 0; offset < domain_count; ++offset) {
                const size_t domain =
                    (transfer.next_schedule_domain + offset) % domain_count;
                auto& state = transfer.domains[domain];
                if (state.active || state.admitted || state.retired ||
                    state.mutation_complete || state.pending == nullptr) {
                    continue;
                }
                if (!AdmitBottomEpochDomainLocked(
                        transfer, domain, minimum_lane_bytes)) {
                    continue;
                }
                uint64_t partial_limit = 0;
                {
                    std::lock_guard<std::mutex> memory_lock(
                        transfer.memory_mutex);
                    if (transfer.memory_live_bytes >
                        transfer.memory_limit_bytes) {
                        std::abort();
                    }
                    partial_limit = transfer.memory_limit_bytes -
                        transfer.memory_live_bytes;
                }
                auto work = state.pending;
                if (!PrepareBottomEpochRouteSliceLocked(
                        transfer, work, partial_limit)) {
                    std::abort();
                }
                state.pending = nullptr;
                transfer.next_schedule_domain =
                    (domain + 1) % domain_count;
                SubmitPreparedBottomEpochRouteLocked(
                    transfer, domain, work);
                submitted = true;
                break;
            }
        }
        if (submitted) continue;

        // With no task capable of releasing credit, failure to admit any
        // remaining journal is a structural sizing error rather than a reason
        // to violate the cap or deadlock the route batch.
        if (transfer.active_tasks == 0) {
            for (const auto& state : transfer.domains) {
                if (state.pending != nullptr) {
                    throw std::length_error(
                        "route domain cannot complete within transient cap");
                }
            }
        }
        break;
    }
}

// domain_mutex is held. Cohorts are released in key-range order even if a
// later wave happens to finish first. Each work item then owns one physical
// hash domain and the cohort's already-combined journal, so the relocation
// primitive never rebuilds a chunk once per key range.
static void ReleaseReadyBottomEpochCohortsLocked(
    BottomEpochRouteTransfer& transfer) {
    while (transfer.next_cohort_to_release < transfer.cohorts.size()) {
        const size_t cohort_index = transfer.next_cohort_to_release;
        auto& cohort = transfer.cohorts[cohort_index];
        if (cohort.arrived_producers != cohort.expected_producers ||
            !cohort.writers_finalized) {
            break;
        }
        if (cohort.released || cohort.expected_producers == 0 ||
            transfer.domains.size() != transfer.route_domain_count) {
            std::abort();
        }
        for (size_t domain = 0; domain < transfer.route_domain_count;
             ++domain) {
            auto& state = transfer.domains[domain];
            if (!state.work_ready) continue;
            BottomEpochRouteWork* work = &state.work;
            if (work->scratch == nullptr ||
                work->next_extent == kNoBottomEpochRouteExtent ||
                work->remaining == 0 ||
                work->scheduler_domain != domain ||
                work->key_epoch != cohort_index) {
                std::abort();
            }
            uint64_t records = 0;
            uint32_t extent_index = work->next_extent;
            while (extent_index != kNoBottomEpochRouteExtent) {
                if (extent_index >= transfer.extent_capacity ||
                    transfer.extents == nullptr) {
                    std::abort();
                }
                const auto& extent = transfer.extents[extent_index];
                if (extent.records == 0 ||
                    records > UINT64_MAX - extent.records) {
                    std::abort();
                }
                records += extent.records;
                extent_index = extent.next;
            }
            if (records != work->remaining) std::abort();
            transfer.work_items.fetch_add(1, std::memory_order_relaxed);
            if (state.journal_routes > UINT64_MAX - records)
                std::abort();
            state.journal_routes += records;
            if (state.pending != nullptr) std::abort();
            state.pending = work;
        }
        cohort.released = true;
        transfer.key_epochs.fetch_add(1, std::memory_order_relaxed);
        ++transfer.next_cohort_to_release;
    }
}

static uint64_t FinalizeBottomEpochRouteCohort(
    BottomEpochRouteTransfer& transfer, size_t cohort_index) {
    if (cohort_index >= transfer.cohorts.size()) std::abort();
    auto& cohort = transfer.cohorts[cohort_index];
    if (!cohort.writers_finalizing || cohort.writers_finalized ||
        cohort.writer_count != transfer.route_domain_count ||
        !cohort.writers ||
        transfer.domains.size() != transfer.route_domain_count) {
        std::abort();
    }
    uint64_t tail_wait_ns = 0;
    // First submit every nonempty tail. A writer which ended exactly on a
    // full block may still be owned by a route worker; waiting here also makes
    // its block reusable before deciding whether a tail remains.
    for (size_t domain = 0; domain < transfer.route_domain_count;
         ++domain) {
        auto& writer = cohort.writers[domain];
        std::unique_lock<std::mutex> writer_lock(writer.mutex);
        const uint64_t reuse_wait_ns = WaitBottomEpochDomainWriteLocked(
            transfer, writer, writer_lock);
        if (tail_wait_ns > UINT64_MAX - reuse_wait_ns) std::abort();
        tail_wait_ns += reuse_wait_ns;
        if (writer.fill != 0) {
            const uint64_t queue_wait_ns =
                SubmitBottomEpochDomainWriteLocked(transfer, writer);
            if (tail_wait_ns > UINT64_MAX - queue_wait_ns) std::abort();
            tail_wait_ns += queue_wait_ns;
        }
    }

    // This is the only correctness cohort, so no route mutation task has been
    // released into this batch yet. Drain all write tasks before publishing
    // extent chains to the consumer scheduler.
    const auto drain_begin = std::chrono::steady_clock::now();
    transfer.pipeline->Wait(transfer.batch);
    const uint64_t drain_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - drain_begin).count());
    transfer.producer_write_drain_ns.fetch_add(
        drain_ns, std::memory_order_relaxed);
    if (tail_wait_ns > UINT64_MAX - drain_ns) std::abort();
    tail_wait_ns += drain_ns;
    {
        std::lock_guard<std::mutex> admission_lock(
            transfer.producer_write_mutex);
        if (transfer.producer_write_tasks_inflight != 0)
            std::abort();
    }

    // Every extent is now complete and visible through the batch completion
    // synchronization. Construct consumer work only after that boundary, then
    // release the producer blocks' reservation.
    for (size_t domain = 0; domain < transfer.route_domain_count;
         ++domain) {
        auto& writer = cohort.writers[domain];
        std::unique_lock<std::mutex> writer_lock(writer.mutex);
        (void)WaitBottomEpochDomainWriteLocked(
            transfer, writer, writer_lock);
        if (writer.fill != 0) std::abort();
        if (writer.records == 0) {
            if (writer.physical_bytes != 0 ||
                writer.first_extent != kNoBottomEpochRouteExtent ||
                writer.last_extent != kNoBottomEpochRouteExtent) {
                std::abort();
            }
            writer.block = DirectScratchBlock{};
            continue;
        }
        if (writer.physical_bytes == 0 ||
            writer.first_extent == kNoBottomEpochRouteExtent ||
            writer.last_extent == kNoBottomEpochRouteExtent ||
            writer.scratch == nullptr ||
            writer.scratch != cohort.scratch.get()) {
            std::abort();
        }
        auto& state = transfer.domains[domain];
        if (state.work_ready || state.pending != nullptr) std::abort();
        BottomEpochRouteWork* work = &state.work;
        work->scratch = cohort.scratch.get();
        work->next_extent = writer.first_extent;
        work->scheduler_domain = domain;
        work->key_epoch = cohort_index;
        work->remaining = writer.records;
        work->map_transient_bytes =
            transfer.map->PublishedRelocationMapTransientUpperBound(
                transfer.domain_bits, domain, transfer.output_value,
                transfer.mutation_input_values);
        transfer.map_transient_reserve_peak_bytes = std::max(
            transfer.map_transient_reserve_peak_bytes,
            work->map_transient_bytes);
        state.mutation_complete = false;
        state.work_ready = true;
        writer.block = DirectScratchBlock{};
    }
    if (cohort.scratch == nullptr || cohort.scratch->fd < 0 ||
        cohort.scratch->next_offset.load(std::memory_order_relaxed) !=
            transfer.producer_write_bytes.load(std::memory_order_relaxed)) {
        std::abort();
    }
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (cohort.producer_buffer_bytes == 0 ||
            transfer.memory_live_bytes < cohort.producer_buffer_bytes) {
            std::abort();
        }
        transfer.memory_live_bytes -= cohort.producer_buffer_bytes;
    }
    transfer.pipeline->ReleaseRouteMemory(
        cohort.producer_buffer_bytes, 0, 0);
    return tail_wait_ns;
}

static void QueueBottomEpochRoutes(BottomEpochRouteTransfer& transfer,
                                   PartitionOutput& part,
                                   size_t producer_partition) {
    if (transfer.domains.size() != transfer.route_domain_count ||
        producer_partition >= transfer.producer_cohorts.size()) {
        std::abort();
    }
    transfer.producer_partitions.fetch_add(1, std::memory_order_relaxed);
    const size_t cohort_index =
        transfer.producer_cohorts[producer_partition];
    bool finalize = false;
    {
        std::lock_guard<std::mutex> lock(transfer.domain_mutex);
        if (cohort_index >= transfer.cohorts.size()) std::abort();
        auto& cohort = transfer.cohorts[cohort_index];
        if (cohort.released || cohort.writers_finalizing ||
            cohort.arrived_producers >= cohort.expected_producers) {
            std::abort();
        }
        ++cohort.arrived_producers;
        if (cohort.arrived_producers == cohort.expected_producers) {
            cohort.writers_finalizing = true;
            finalize = true;
        }
    }
    if (!finalize) return;

    const uint64_t tail_write_ns =
        FinalizeBottomEpochRouteCohort(transfer, cohort_index);
    part.t_route_scratch += tail_write_ns / 1e9;
    if (transfer.batch->retry_context != nullptr)
        transfer.batch->retry_context->NotifyForTesting(
            "compaction-epoch-before-route-admission");
    {
        std::lock_guard<std::mutex> lock(transfer.domain_mutex);
        auto& cohort = transfer.cohorts[cohort_index];
        if (!cohort.writers_finalizing || cohort.writers_finalized)
            std::abort();
        cohort.writers_finalized = true;
        ReleaseReadyBottomEpochCohortsLocked(transfer);
        ScheduleBottomEpochRoutesLocked(transfer);
    }
}

static void WaitBottomEpochRoutes(BottomEpochRouteTransfer& transfer) {
    transfer.pipeline->Wait(transfer.batch);
    // A stop can prevent scheduling any consumer, or a successor after an
    // accepted task finishes. The joined batch then has no callback exception
    // to rethrow, but its pending routes are deliberately unfinished. Preserve
    // the explicit owner's terminal cause before asserting normal completion;
    // unwinding retains source authority and debt until routing retirement.
    if (transfer.batch->retry_context != nullptr)
        transfer.batch->retry_context->ThrowIfCompactionStopped();
    std::lock_guard<std::mutex> lock(transfer.domain_mutex);
    SampleBottomEpochActivityLocked(transfer);
    for (const auto& domain : transfer.domains) {
        if (domain.active || domain.admitted || !domain.mutation_complete ||
            !domain.retired ||
            domain.debt_reserved_bytes != 0 || domain.pending != nullptr) {
            std::abort();
        }
    }
    for (const auto& retirement : transfer.retirement_domains) {
        if (retirement.active || retirement.submitted ||
            !retirement.retired) {
            std::abort();
        }
    }
    if (transfer.active_tasks != 0 || transfer.admitted_domains != 0 ||
        transfer.active_retirements != 0) {
        std::abort();
    }
    if (transfer.next_cohort_to_release != transfer.cohorts.size() ||
        transfer.producer_partitions.load(std::memory_order_relaxed) !=
            transfer.producer_partition_count) {
        std::abort();
    }
    for (const auto& cohort : transfer.cohorts) {
        if (!cohort.released || !cohort.writers_finalized ||
            cohort.arrived_producers != cohort.expected_producers) {
            std::abort();
        }
    }
    for (auto& cohort : transfer.cohorts) {
        if (cohort.scratch == nullptr || cohort.scratch->fd < 0 ||
            cohort.scratch->path.empty()) {
            std::abort();
        }
        const auto close_begin = std::chrono::steady_clock::now();
        if (axiom::storage::close(cohort.scratch->fd) != 0) std::abort();
        cohort.scratch->fd = -1;
        transfer.read_close_ns.fetch_add(
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - close_begin).count()),
            std::memory_order_relaxed);
        const int result = axiom::storage::unlink(cohort.scratch->path.c_str());
        if (result != 0 && errno != ENOENT) std::abort();
        cohort.scratch->path_handed_off = true;
        const uint64_t bytes = cohort.scratch->next_offset.load(
            std::memory_order_relaxed);
        const uint64_t prior = transfer.scratch_live_bytes.fetch_sub(
            bytes, std::memory_order_relaxed);
        if (prior < bytes) std::abort();
        transfer.pipeline->AccountScratchUnlink(bytes);
    }
    if (transfer.next_extent.load(std::memory_order_relaxed) >
        transfer.extent_capacity) {
        std::abort();
    }
    if (transfer.scratch_live_bytes.load(std::memory_order_relaxed) != 0)
        std::abort();
    if (transfer.retired_domains.load(std::memory_order_relaxed) !=
            transfer.retirement_domains.size() ||
        transfer.retired_routes.load(std::memory_order_relaxed) !=
            transfer.deferred_routes.load(std::memory_order_relaxed)) {
        std::abort();
    }
    const uint64_t persistent_route_bytes =
        transfer.extent_index_bytes + transfer.scheduler_metadata_bytes;
    {
        std::lock_guard<std::mutex> memory_lock(transfer.memory_mutex);
        if (transfer.memory_live_bytes != persistent_route_bytes ||
            transfer.map_debt_live_bytes != 0) {
            std::abort();
        }
        transfer.memory_live_bytes -= persistent_route_bytes;
    }
    transfer.pipeline->ReleaseRouteMemory(
        persistent_route_bytes, 0, 0);
    transfer.extent_index = DirectScratchBlock{};
    transfer.extents = nullptr;
    for (auto& cohort : transfer.cohorts) {
        cohort.writers.Clear();
        cohort.writer_count = 0;
        cohort.scratch.reset();
    }
    std::vector<size_t>{}.swap(transfer.producer_cohorts);
    transfer.domains.Clear();
    transfer.retirement_domains.Clear();
    std::vector<BottomEpochRouteCohort>{}.swap(transfer.cohorts);
}

bool WriteRunMetadataBytes(int fd, const uint8_t* data, size_t size,
                           std::error_code& error) {
    while (size != 0) {
        const ssize_t written = axiom::storage::write(fd, data, size);
        if (written > 0) {
            data += static_cast<size_t>(written);
            size -= static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        error = written < 0
            ? std::error_code(errno, std::system_category())
            : std::make_error_code(std::errc::io_error);
        return false;
    }
    return true;
}

// Compatibility images are private temporary files until fsync/close/rename.
// Coalesce their many scalar/header writes without buffering any published
// file or changing descriptor-wide visibility. In pool mode each tiny write
// otherwise becomes a separate direct-page read-modify-write.
class CompatMetadataStreamWriter {
public:
    explicit CompatMetadataStreamWriter(int fd) : fd_(fd) {}
    ~CompatMetadataStreamWriter() {
        if (!buffer_) return;
        RecordTrackedHeapDeallocation(TrackedHeapTag::kRunMetadataIo,
                                      buffer_, kBufferBytes);
        std::free(buffer_);
    }
    CompatMetadataStreamWriter(const CompatMetadataStreamWriter&) = delete;
    CompatMetadataStreamWriter& operator=(const CompatMetadataStreamWriter&) = delete;

    bool Append(const uint8_t* data, size_t size, std::error_code& error) {
        if (size == 0) return true;
        if (!buffer_) {
            void* memory = nullptr;
            const int result = ::posix_memalign(&memory, kPageSize, kBufferBytes);
            if (result != 0) {
                error = std::error_code(result, std::system_category());
                return false;
            }
            buffer_ = static_cast<uint8_t*>(memory);
            RecordTrackedHeapAllocation(TrackedHeapTag::kRunMetadataIo,
                                        buffer_, kBufferBytes);
        }
        while (size != 0) {
            const size_t copied = std::min(size, kBufferBytes - used_);
            std::memcpy(buffer_ + used_, data, copied);
            used_ += copied;
            data += copied;
            size -= copied;
            if (used_ == kBufferBytes && !Finish(error)) return false;
        }
        return true;
    }

    bool Finish(std::error_code& error) {
        if (!WriteRunMetadataBytes(fd_, buffer_, used_, error)) return false;
        used_ = 0;
        return true;
    }

private:
    static constexpr size_t kBufferBytes = 64 * 1024;
    int fd_;
    uint8_t* buffer_ = nullptr;
    size_t used_ = 0;
};

template <typename WriteBody>
bool AtomicWriteRunMetadataFile(const std::string& path,
                                WriteBody&& write_body,
                                std::error_code& error) {
    PhaseTrace trace(path);
    const std::string tmp = path + ".tmp";
    const int fd = axiom::storage::open(tmp.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        error = std::error_code(errno, std::system_category());
        return false;
    }
    trace.Mark("compat-open");

    const auto discard_tmp = [&] {
        (void)axiom::storage::close(fd);
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
    };
    CompatMetadataStreamWriter writer(fd);
    if (!write_body(writer, error) || !writer.Finish(error)) {
        if (!error) error = std::make_error_code(std::errc::io_error);
        discard_tmp();
        return false;
    }
    trace.Mark("compat-write");

    int sync_result;
    do {
        sync_result = axiom::storage::fsync(fd);
    } while (sync_result != 0 && errno == EINTR);
    trace.Mark("compat-fsync");
    if (sync_result != 0) {
        error = std::error_code(errno, std::system_category());
        discard_tmp();
        return false;
    }
    if (axiom::storage::close(fd) != 0) {
        error = std::error_code(errno, std::system_category());
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return false;
    }

    axiom::storage::fs::rename(tmp, path, error);
    trace.Mark("compat-close-rename");
    if (error) {
        std::error_code ignored;
        axiom::storage::fs::remove(tmp, ignored);
        return false;
    }
    return true;
}

}  // namespace

// Atomically persist a run's three metadata files (bmeta/vpmeta/csmeta) from
// an assembled BucketMetadata: write-temp + fsync + rename per file, so a
// failure or crash mid-write leaves the previous files intact and the
// on-disk metadata always describes a complete readable prefix of the run.
// One writer for BOTH the per-seal persist (PERSIST-BEFORE-REMOVE, below)
// and the commit-time finale — an append-mode commit over seal-persisted
// files would corrupt them, so append-mode metadata writes no longer exist.
bool WriteRunMetaFilesAtomic(const std::string& data_directory,
                             const std::string& bucket_id,
                             const BucketMetadata& meta,
                             std::error_code& error) {
    const std::string base = data_directory + "/" + bucket_id;
    PhaseTrace trace(base);

    // Stream the compatibility images from their already-resident fields.
    // Building a second, contiguous bmeta image transiently allocated 99.82 MiB
    // at 1B and left most of its glibc arena resident after publication.
    if (!AtomicWriteRunMetadataFile(
            base + ".bmeta",
            [&](CompatMetadataStreamWriter& writer, std::error_code& io_error) {
                std::array<uint8_t,
                           2 * sizeof(uint64_t) + sizeof(uint32_t) +
                               VARINT_MAX_BYTES> header{};
                for (const ChunkEntry& chunk : meta.chunks) {
                    const size_t compressed_size = chunk.compressed_data.size();
                    if (compressed_size > std::numeric_limits<uint32_t>::max()) {
                        io_error = std::make_error_code(
                            std::errc::value_too_large);
                        return false;
                    }
                    size_t offset = 0;
                    std::memcpy(header.data() + offset,
                                &chunk.start_page_index, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    std::memcpy(header.data() + offset,
                                &chunk.end_page_index, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    std::memcpy(header.data() + offset,
                                &chunk.num_separators, sizeof(uint32_t));
                    offset += sizeof(uint32_t);
                    const size_t encoded = EncodeVarint(
                        header.data() + offset, VARINT_MAX_BYTES,
                        static_cast<uint32_t>(compressed_size));
                    if (encoded == 0) {
                        io_error = std::make_error_code(
                            std::errc::invalid_argument);
                        return false;
                    }
                    offset += encoded;
                    if (!writer.Append(header.data(), offset, io_error) ||
                        !writer.Append(
                            chunk.compressed_data.data(), compressed_size,
                            io_error)) {
                        return false;
                    }
                }
                return true;
            },
            error)) {
        return false;
    }
    if (!AtomicWriteRunMetadataFile(
            base + ".csmeta",
            [&](CompatMetadataStreamWriter& writer, std::error_code& io_error) {
                std::array<uint8_t, VARINT_MAX_BYTES> length{};
                for (const auto& separator : meta.chunk_separators) {
                    if (separator.size() >
                        std::numeric_limits<uint32_t>::max()) {
                        io_error = std::make_error_code(
                            std::errc::value_too_large);
                        return false;
                    }
                    const size_t encoded = EncodeVarint(
                        length.data(), length.size(),
                        static_cast<uint32_t>(separator.size()));
                    if (encoded == 0) {
                        io_error = std::make_error_code(
                            std::errc::invalid_argument);
                        return false;
                    }
                    if (!writer.Append(length.data(), encoded, io_error) ||
                        !writer.Append(separator.data(), separator.size(), io_error)) {
                        return false;
                    }
                }
                return true;
            },
            error)) {
        return false;
    }
    // The L0 marker is reserved before writing. Legacy recovery accepts the
    // compatibility bitmap by itself, which cannot identify a typed codec or
    // its sequence base. Commit typed metadata BEFORE exposing that bitmap;
    // a crash must never make v2 SST bytes look like a legacy-format run.
    const bool typed = meta.record_format != kLegacyRecordFormat ||
        meta.page_format != kLegacyPageFormat;
    if (typed) {
        error = meta.finalize_runmeta_atomic(data_directory);
        if (error) return false;
    }
    // Preserve the split-format prerequisite barrier for legacy recovery.
    {
        int prerequisites_fd = detail::OpenFlushFile(data_directory,
            O_RDONLY | O_DIRECTORY | O_CLOEXEC, "metadata-directory-open");
        detail::StorageFdGuard directory_owner(prerequisites_fd);
        detail::SyncUnreplayableFile(prerequisites_fd, "metadata-directory-fsync");
        detail::CloseUnreplayableFile(prerequisites_fd, "metadata-directory-close");
    }
    if (!AtomicWriteRunMetadataFile(
            base + ".vpmeta",
            [&](CompatMetadataStreamWriter& writer, std::error_code& io_error) {
                return writer.Append(
                    meta.valid_pages_bitmap.data(),
                    meta.valid_pages_bitmap.size(), io_error);
            },
            error)) {
        return false;
    }
    // The legacy triplet remains for compatibility and tooling, but rmeta is
    // the single recovery commit point. A crash before this rename observes
    // the preceding fragment manifest; a crash after it observes this one.
    // Finalization owns the persist-before-prune ordering. Generic fragment
    // deletion still uses a durability barrier in source retirement/rollback.
    if (!typed) {
        error = meta.finalize_runmeta_atomic(data_directory);
        if (error) return false;
    }
    trace.Mark("commit-all-metadata");
    return true;
}

namespace {

// The merge body of a compaction (Stage A2 extraction,
// docs/partitioned_merges.md): K-way-merge the input runs and write the
// output run's sstables plus per-sstable .trl hash segments, with sstable
// ids starting at first_sstable_id (partition p writes ids from its own
// block; chunk page indices derive from the sstable id, so id blocks
// compose without renaming). Everything else -- output-id allocation, the
// metadata end-writes, registration, the route-flip sweep, input deletion --
// stays with the caller. On failure sets error and returns false; partial
// output files may remain (unchanged semantics: a run only exists once
// RegisterCompactedRun lands, orphans are recovery's problem).
bool MergePartition(const std::string& data_directory,
                    const std::string& output_bucket_id,
                    const std::vector<PartitionInputRun>& input_runs,
                    uint64_t first_sstable_id,
                    size_t pages_before_flush,
                    size_t chunk_num_pages,
                    int zstd_compression_level,
                    bool align_small_records,
                    TRLMap* trl_map,
                    // Input runs' bucket numbers for the INLINE route flip
                    // (empty = flip disabled, e.g. trl_map == nullptr).
                    const std::vector<uint16_t>& flip_input_numbers,
                    // Parallel to input_runs. False for direct memory inputs:
                    // they contribute output witnesses but own no old route.
                    const std::vector<uint8_t>& routed_inputs,
                    uint16_t flip_output_num,
                    PartitionOutput& out,
                    std::error_code& error,
                    // Key range this partition owns: lower-inclusive, upper-exclusive;
                    // empty = unbounded on that side. max_sstables (0 = unlimited)
                    // bounds the partition's id block — exceeding it aborts loudly.
                    const std::vector<uint8_t>& lower_bound = {},
                    const std::vector<uint8_t>& upper_bound = {},
                    uint64_t max_sstables = 0,
                    // IN-PLACE BOTTOM RELABEL: index into input_runs of the resident bottom
                    // run whose level will be RELABELED at commit rather than reset (-1 =
                    // disabled, today's insert-every-key path). Its keys already hold a
                    // route in that level, and the relabel retargets them at the output id
                    // for free -- so staging an insert for them would create a SECOND entry
                    // per key. Only keys the resident did not contribute get flipped.
                    int resident_input_idx = -1,
                    bool refresh_resident_routes = false,
                    const std::vector<uint16_t>* refresh_source_values = nullptr,
                    // Index of the resident bottom run among the inputs, for OVERLAP
                    // MEASUREMENT only (-1 = off). Independent of resident_input_idx so the
                    // estimator runs with the relabel path disabled.
                    int overlap_input_idx = -1,
                    // EAGER SUPERSESSION (all three non-null + flag => active): shared
                    // seal-snapshot state, this partition's ordinal in it, and the
                    // publish callback invoked with each union snapshot.
                    SealShared* seal_shared = nullptr,
                    size_t seal_part = 0,
                    const std::function<void(BucketMetadata)>* on_seal_publish = nullptr,
                    const std::function<void(BucketMetadata&&, size_t,
                                             const std::vector<size_t>&, bool)>*
                        on_durable_seal = nullptr,
                    bool spill_source_provenance = false,
                    bool emit_trl_segments = true,
                    bool reader_prefetch = true,
                    CompactionReadPipeline* read_pipeline = nullptr,
                    InlineRouteTransfer* inline_routes = nullptr,
                    size_t inline_part = 0,
                    BottomEpochRouteTransfer* bottom_epoch_routes = nullptr,
                    size_t reader_chunk_bytes = 0,
                    bool weighted_reader_buffers = false,
                    OptionalCompactionIo* optional_io = nullptr,
                    uint32_t output_record_format = kLegacyRecordFormat,
                    uint64_t output_record_base_seq = 0,
                    uint64_t tombstone_gc_before = 0,
                    const RangeTombstoneIndex* range_coverage = nullptr,
                    uint64_t output_file_number = 0,
                    const VersionRetention* retention = nullptr,
                    const MergeOperatorRegistry* merge_operators = nullptr,
                    uint64_t merge_before = 0,
                    const CompactionFilterRegistry* compaction_filters = nullptr,
                    bool output_bottommost = false) {
    DiagnosticScope diagnostics(trl_map ? trl_map->Diagnostics() : current_diagnostic_context);
    const std::string physical_stem = PhysicalRunStem(output_bucket_id, output_file_number);
    // Charges this partition's ON-CPU time against its wall time. cmp-rd/cmp-wr
    // io time is already accounted, so wall - cpu - io is the merge's blocked
    // time: the number that says whether the body is computing or waiting.
    CpuScope cpu_span(CpuAccount::kCompactWork);
    const auto t_enter = std::chrono::steady_clock::now();
    // Open one reader per input run (paths discovered by the caller), then
    // advance past records below the partition's lower bound (bounded by one
    // sstable's worth of skipping — the subset choice guarantees it).
    std::vector<RunCursor> cursors;
    cursors.reserve(input_runs.size());
    const uint64_t lower_bound_prefix = detail::KeyPrefix8(lower_bound.data(), lower_bound.size());
    const uint64_t upper_bound_prefix = detail::KeyPrefix8(upper_bound.data(), upper_bound.size());
    // This fixed workspace dies before the tournament is constructed. The
    // existing fused-reader reserved control page funds <=64 weights, the
    // plan, and its scalar/sqrt scratch; no page/key-count-sized array exists.
    {
        detail::WeightedReaderBufferPlan reader_plan;
        if (weighted_reader_buffers) {
            std::array<uint64_t, detail::WeightedReaderBufferPlan::kMaxInputs> weights{};
            // Include both the coordinator and worker descriptor-weight payloads
            // at the maximum fan-in, without relying on return-value elision.
            // The512B allowance covers scalar frames/padding; the separate512B
            // log buffer below exists only AFTER the1KiB sqrt array has died.
            static_assert(sizeof(reader_plan) + sizeof(weights) +
                sizeof(std::array<long double, detail::WeightedReaderBufferPlan::kMaxInputs>) +
                2u * sizeof(weights) + 512u <= kPageSize,
                "weighted reader controls must fit the existing tournament page");
            bool supported = input_runs.size() <= weights.size();
            for (size_t i = 0; supported && i < input_runs.size(); ++i) {
                supported = input_runs[i].memory_snapshot == nullptr;
                weights[i] = input_runs[i].reader_page_weight;
            }
            if (supported)
                detail::PlanWeightedReaderBuffersInPlace(weights.data(),
                    input_runs.size(), reader_chunk_bytes,
                    SortedRunReader::ResidentBufferBytes(false), reader_plan);
            if (reader_plan.count != 0) {
                uint64_t actual = 0;
                for (size_t i = 0; i < reader_plan.count; ++i) {
                    const uint64_t bytes = CompactionReaderResidentBytes(
                        1, reader_prefetch, reader_plan.chunk_bytes[i]);
                    if (bytes > UINT64_MAX - actual)
                        throw std::overflow_error("weighted reader sum overflows");
                    actual += bytes;
                }
                if (actual != CompactionReaderResidentBytes(
                        input_runs.size(), reader_prefetch, reader_chunk_bytes))
                    throw std::logic_error("weighted readers changed admitted payload");
                if (reader_plan.weighted)
                    g_weighted_reader_ranges.fetch_add(1, std::memory_order_relaxed);
                // One line per range, outside record processing. These are actual
                // pre-Open sizes, not a planner-only claim about resident memory.
                LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                    const auto limits = std::minmax_element(reader_plan.chunk_bytes.begin(),
                        reader_plan.chunk_bytes.begin() + reader_plan.count);
                    std::array<char, 512> line{};
                    const int length = std::snprintf(line.data(), line.size(),
                        "[tiering] weighted-reader-plan out=%s base=%llu inputs=%zu weighted=%d "
                        "uniform-chunk=%zu min-chunk=%zu max-chunk=%zu payload=%zu "
                        "resident=%llu prefetch=%d\n",
                        output_bucket_id.c_str(), static_cast<unsigned long long>(first_sstable_id),
                        reader_plan.count, static_cast<int>(reader_plan.weighted), reader_chunk_bytes,
                        *limits.first, *limits.second, reader_plan.total_bytes,
                        static_cast<unsigned long long>(actual), static_cast<int>(reader_prefetch));
                    if (length > 0)
                        log.write(line.data(), std::min<size_t>(
                            static_cast<size_t>(length), line.size() - 1u));
                });
            }
        }
        size_t reader_index = 0;
        for (const PartitionInputRun& run : input_runs) {
            const size_t this_chunk_bytes = reader_plan.count != 0
                ? reader_plan.chunk_bytes[reader_index] : reader_chunk_bytes;
            ++reader_index;
            if (run.memory_snapshot != nullptr) {
                RunCursor cur;
                cur.memory = run.memory_snapshot;
                cur.recency_rank = run.recency_rank;
                cur.has_current = !cur.memory->empty();
                if (!lower_bound.empty()) {
                    size_t lo = 0;
                    size_t hi = cur.memory->size();
                    while (lo < hi) {
                        const size_t mid = lo + (hi - lo) / 2;
                        if (MemSpanLessVector((*cur.memory)[mid].key(), lower_bound))
                            lo = mid + 1;
                        else
                            hi = mid;
                    }
                    cur.memory_pos = lo;
                    cur.has_current = lo < cur.memory->size();
                }
                cur.RefreshKeyPrefix(cur.has_current);
                cursors.push_back(std::move(cur));
                continue;
            }
            if (run.sst_paths.empty() || run.discard_entire_run) {
                // Keep its contributor ordinal for exact route masks. The
                // input's range coverage is owned by the job, not this cursor.
                cursors.emplace_back();
                continue;
            }
            auto reader = std::make_unique<SortedRunReader>();
            if (!reader->Open(run.sst_paths, run.vpmeta_path, run.skip_leading_partial,
                              run.start_page, reader_prefetch, read_pipeline,
                              this_chunk_bytes, optional_io, run.record_format,
                              run.record_base_seq, run.legacy_sequence, run.page_format, run.checksum_kind,
                              current_diagnostic_context, run.source_extents.get(),
                              run.source_sst_begin, current_io_retry_context)) {
                error = reader->Status() ? reader->Status() :
                    std::make_error_code(std::errc::io_error);
                // Opening a damaged input or refusing its allocation must
                // take the same terminal unwind as a cursor failure. Normal
                // environmental stat/open refusals retry inside Open first.
                // Latch before unwinding: route owners consult this state
                // while joining work and retaining recovery inputs.
                if (current_io_retry_context) {
                    current_io_retry_context->BeginFailure(error.value());
                }
                throw IoShutdownError(error.value());
            }
            RunCursor cur;
            cur.reader = std::move(reader);
            cur.recency_rank = run.recency_rank;
            cursors.push_back(std::move(cur));
        }
    }
    // Fill the shared async service before consuming any first record. Legacy
    // direct callers keep their original first synchronous read and therefore
    // do not multiply initial I/O through their per-cursor worker fallback.
    if (read_pipeline != nullptr) {
        for (RunCursor& cur : cursors)
            if (cur.reader) cur.reader->PrimePrefetch();
    }
    for (RunCursor& cur : cursors) {
        if (!cur.reader) continue;
        cur.has_current = cur.Advance();
        if (!lower_bound.empty()) {
            while (cur.has_current && CompareCursorBound(cur, lower_bound_prefix, lower_bound) < 0)
                cur.has_current = cur.Advance();
        }
    }
    const auto t_open = std::chrono::steady_clock::now();
    uint64_t keys_emitted = 0;

    std::array<int, kTransferBuckets> output_domain_fds;
    std::array<int, kTransferBuckets> source_domain_fds;
    std::array<DirectScratchBlock, kTransferBuckets> output_domain_bufs;
    std::array<DirectScratchBlock, kTransferBuckets> source_domain_bufs;
    std::array<size_t, kTransferBuckets> output_domain_fills{};
    std::array<size_t, kTransferBuckets> source_domain_fills{};
    output_domain_fds.fill(-1);
    source_domain_fds.fill(-1);
    struct ProvenanceFdGuard {
        std::array<int, kTransferBuckets>& output;
        std::array<int, kTransferBuckets>& source;
        ~ProvenanceFdGuard() {
            for (int fd : output) if (fd >= 0) axiom::storage::close(fd);
            for (int fd : source) if (fd >= 0) axiom::storage::close(fd);
        }
    } provenance_owners{output_domain_fds, source_domain_fds};
    out.source_hash_counts.assign(input_runs.size(), 0);
    if (spill_source_provenance) {
        for (size_t b = 0; b < kTransferBuckets; ++b) {
            std::ostringstream base;
            base << data_directory << "/" << physical_stem << "-" << std::hex
                 << first_sstable_id << "-transfer-domain-" << b;
            out.output_domain_paths[b] = base.str() + ".out";
            out.source_domain_paths[b] = base.str() + ".src";
            for (uint64_t attempt = 0;;) {
                output_domain_fds[b] = axiom::storage::open(out.output_domain_paths[b].c_str(),
                                             O_WRONLY | O_CREAT | O_TRUNC |
                                                 O_DIRECT | O_CLOEXEC,
                                             0644);
                const int e = errno ? errno : EIO;
                if (output_domain_fds[b] >= 0) break;
                if (IoErrnoIsBug(e)) std::abort();
                IoRetryBackoff("provenance-open", e, ++attempt, data_directory.c_str());
            }
            for (uint64_t attempt = 0;;) {
                source_domain_fds[b] = axiom::storage::open(out.source_domain_paths[b].c_str(),
                                             O_WRONLY | O_CREAT | O_TRUNC |
                                                 O_DIRECT | O_CLOEXEC,
                                             0644);
                if (source_domain_fds[b] >= 0) break;
                const int e = errno ? errno : EIO;
                if (IoErrnoIsBug(e)) std::abort();
                IoRetryBackoff("provenance-open", e, ++attempt, data_directory.c_str());
            }
            output_domain_bufs[b].Reset(kRouteScratchDirectAlignment);
            source_domain_bufs[b].Reset(kRouteScratchDirectAlignment);
        }
    }
    const bool coalesced_bottom_epoch = bottom_epoch_routes != nullptr;
    BottomEpochRouteProducerStaging bottom_epoch_producer_staging_storage;
    BottomEpochRouteProducerStaging* bottom_epoch_producer_staging = nullptr;
    if (coalesced_bottom_epoch) {
        bottom_epoch_producer_staging =
            &bottom_epoch_producer_staging_storage;
        InitializeBottomEpochProducerStaging(
            *bottom_epoch_routes, *bottom_epoch_producer_staging);
    }
    auto write_direct_scratch = [&](int fd, DirectScratchBlock& block,
                                    size_t bytes, const char* what) {
        if (bytes == 0 || bytes > block.size() ||
            bytes % kRouteScratchDirectAlignment != 0) {
            std::abort();
        }
        size_t offset = 0;
        uint64_t attempt = 0;
        while (offset < bytes) {
            const size_t remaining = bytes - offset;
            IoScope io(IoAccount::kCompactWrite, remaining, 1, CurrentIoMaxTransferBytes());
            const ssize_t n = axiom::storage::write(fd, block.data() + offset, remaining);
            const int write_error = n < 0 ? (errno ? errno : EIO) : 0;
            io.Settle(n);
            if (n > 0) {
                const size_t consumed = static_cast<size_t>(n);
                if (consumed > remaining) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                        log << "[tiering] FATAL: oversized direct "
                                  << what << " write" << std::endl;
                    });
                    std::abort();
                }
                // A real accepted prefix may leave this O_DIRECT stream at
                // an offset from which no aligned continuation is possible.
                // Keep its source authority and stop before route retirement;
                // do not replay the complete write or pretend it completed.
                if (consumed != remaining && consumed % kRouteScratchDirectAlignment != 0)
                    FailIoTerminal(EIO, "compaction-provenance-short-write");
                offset += consumed;
                continue;
            }
            const int e = n == 0 ? EIO : write_error;
            if (e == EINTR) continue;
            if (IoErrnoIsBug(e)) std::abort();
            IoRetryBackoff(what, e, ++attempt, data_directory.c_str());
        }
    };
    auto flush_source_domain = [&](size_t b) {
        DirectScratchBlock& block = source_domain_bufs[b];
        size_t& fill = source_domain_fills[b];
        if (fill == 0) return;
        RouteScratchBlockHeader header;
        header.magic = kProvenanceScratchBlockMagic;
        header.record_bytes = sizeof(TransferSourceRecord);
        header.count = static_cast<uint32_t>(fill);
        header.capacity = static_cast<uint32_t>(
            DirectScratchRecordCapacity(
                block.size(), sizeof(TransferSourceRecord)));
        if (fill > header.capacity) std::abort();
        std::memcpy(block.data(), &header, sizeof(header));
        write_direct_scratch(
            source_domain_fds[b], block, block.size(),
            "provenance-source-direct-write");
        fill = 0;
    };
    auto flush_output_domain = [&](size_t b) {
        DirectScratchBlock& block = output_domain_bufs[b];
        size_t& fill = output_domain_fills[b];
        if (fill == 0) return;
        RouteScratchBlockHeader header;
        header.magic = kProvenanceScratchBlockMagic;
        header.record_bytes = sizeof(uint64_t);
        header.count = static_cast<uint32_t>(fill);
        header.capacity = static_cast<uint32_t>(
            DirectScratchRecordCapacity(block.size(), sizeof(uint64_t)));
        if (fill > header.capacity) std::abort();
        std::memcpy(block.data(), &header, sizeof(header));
        write_direct_scratch(
            output_domain_fds[b], block, block.size(),
            "provenance-output-direct-write");
        fill = 0;
    };
    uint64_t sstable_id = first_sstable_id;
    std::ostringstream sstable_name;
    sstable_name << data_directory << "/" << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    std::string sstable_file_path = sstable_name.str();

    int sstable_fd = -1;
    detail::StorageFdGuard sstable_owner(sstable_fd);
    for (uint64_t attempt = 0;; ) {
        if (!InjectIoFailure("sst-open")) {
            sstable_fd = axiom::storage::open(sstable_file_path.c_str(),
                              O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
            if (sstable_fd >= 0) break;
        }
        const int e_ = errno ? errno : EIO;
        if (IoErrnoIsBug(e_)) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[compaction] FATAL bug-class open errno=" << e_ << " "
                          << sstable_file_path << std::endl;
            });
            std::abort();
        }
        IoRetryBackoff("sst-open", e_, ++attempt, data_directory.c_str());
    }
    // MERGE WRITE UNIT: 1MB, independent of the flush path's unit. 64KB units
    // left the async writer backpressured (Acquire = 2.8-3.9s of an 11.3s
    // deep-merge loop) and this device measures 331 MB/s at 64KB writes vs
    // 397 at 1MB -- merge output is strictly sequential, so take the large
    // unit. All buffer-relative logic below is generic in the unit; 256
    // divides 16384 and satisfies ValidateFlushParams' constraints.
    pages_before_flush = kCompactionWritePages;
    const size_t buffer_size = kPageSize * pages_before_flush;
    // Merge output pages go through AsyncPageWriter for the same reason as the
    // flush path (see async_page_writer.h): this thread alternates heavy CPU
    // (merge loop, prefix compression, TRLMap route-flip) with blocking
    // O_DIRECT writes, so the device sat at ~41-63% of its capability. In churn
    // compaction is the DOMINANT byte consumer -- its read traffic alone is
    // 228 MB/s and it writes 2.5x the bytes per user op that a load does -- so
    // decoupling here matters more in steady state than the flush side did.
    // The complete buffer allowance is already funded by the compaction
    // workspace reservation. Reuse completed pages until the SST drain:
    // discarding every 1 MiB write made the producer fault those same pages
    // back in on its next fill. The writer clears only the submitted prefix,
    // and Drain releases idle buffers without touching a producer-held one.
    AsyncPageWriter page_writer(
        buffer_size, static_cast<int>(kCompactionWriteBuffersPerRange),
        IoAccount::kCompactWrite, AsyncPageWriter::RecyclePolicy::kReuseUntilDrain,
        AsyncPageWriter::WriteMode::kSequential, optional_io,
        current_io_retry_context, current_io_retry_job,
        storage::MaxTransferBytesForPath(data_directory));
    const int allocation_error = InjectIoFailure("cmp-page-buffer-allocation") ? errno : 0;
    if (allocation_error != 0 || page_writer.alloc_failed()) {
        { LogCurrentDiagnostic(LogLevel::Error, "compaction", [&](std::ostream& log) { log << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " page buffer alloc" << std::endl; }); error = std::error_code(allocation_error ? allocation_error : ENOMEM, std::system_category()); }
        FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
    }
    uint8_t* output_buffer = page_writer.Acquire();  // zeroed by the pool

    std::vector<uint8_t> ovp_acc(pages_before_flush);
    // All metadata streams accumulate in memory and are end-written by the
    // caller at commit (chunk entries stay in chunk_objects — the caller
    // serializes the bmeta bytes from them after any partition rebase).
    // Durability contract unchanged: the run only exists at
    // RegisterCompactedRun, which follows all metadata fsyncs.
    BucketMetadataBytes output_valid_pages;
    std::vector<uint8_t> separator_acc;
    uint64_t num_seps = 0;
    BucketMetadataVector<ChunkEntry> chunk_objects;
    BucketMetadataVector<BucketMetadataBytes> chunk_seps;
    // Exact key frontier for every closed chunk. A seal can land precisely at
    // an SST boundary while the last closed chunk's final value continues in
    // the next (not-yet-readable) file, so partial snapshots may publish a
    // strict prefix of chunk_objects and need that prefix's own last key.
    std::vector<std::vector<uint8_t>> chunk_last_keys;
    uint64_t chunk_start_page = first_sstable_id * 16384;
    uint64_t chunk_valid_pages = 0;  // valid pages in the CURRENT (open) chunk
    BucketMetadataVector<uint64_t> sstable_ids_created;
    sstable_ids_created.push_back(first_sstable_id);

    uint64_t last_byte_pos = 2;
    uint64_t pages_written = 0;
    uint64_t total_pages_written = 0;
    std::vector<uint8_t> last_key;
    std::vector<uint8_t> closed_last_key;
    // Partial publication cannot include the group currently being written.
    // Its route is transferable only after every retained version is readable.
    uint64_t history_group_start_page = UINT64_MAX;

    // EAGER SUPERSESSION pending-removal queue: each flushed hash batch,
    // tagged with the absolute output page position at flush time. A batch's
    // OLD-generation routes are removed only once every page at or before its
    // tag is sealed AND persisted+published (seal -> persist -> publish ->
    // remove; see the seal site below). Bounded: entries drain at every
    // quantum frontier, so at most ~EagerSupersedeSstQuantum() sstables'
    // worth of hashes pends per partition; drained husks are freed.
    struct PendingRemoval {
        std::vector<uint64_t> hashes;
        std::vector<uint64_t> output_hashes;
        // Bit i means input cursor i actually contributed this output key.
        // Removal must preserve this provenance: a truncated route matching
        // the hash in some OTHER input value belongs to another key and must
        // not be consumed. One bit therefore means one value-scoped decrement.
        // Packed little-endian bitsets, mask_bytes bytes per hash. Typical
        // merges have <=8 inputs, reducing provenance from 8B/key to 1B/key
        // without imposing a width limit or selecting another algorithm.
        std::vector<uint8_t> input_masks;
        uint64_t page_tag;
    };
    std::vector<PendingRemoval> pending_rm;
    size_t pending_rm_next = 0;   // drained prefix cursor
    const bool eager_supersede =
        trl_map != nullptr && !flip_input_numbers.empty() && seal_shared != nullptr &&
        on_seal_publish != nullptr;
    // Reused provenance buckets for eager removal. Build all source-specific
    // batches in one pass over each pending hash batch; the old implementation
    // rescanned every hash once per merge input (normally 8x).
    std::vector<std::vector<uint64_t>> rm_hashes_by_input(flip_input_numbers.size());
    std::vector<std::vector<uint64_t>> rm_hashes_inflight(flip_input_numbers.size());
    if (eager_supersede) {
        for (auto& hashes : rm_hashes_by_input) hashes.reserve(65536);
        for (auto& hashes : rm_hashes_inflight) hashes.reserve(65536);
    }
    std::thread rm_thread;
    std::atomic<bool> rm_failed{false};
    int rm_terminal_error = 0; // written by the worker, read only after join
    IoRetryContext* const mutation_retry_context = current_io_retry_context;
    struct RemovalJoinGuard {
        std::thread& t;
        ~RemovalJoinGuard() { if (t.joinable()) t.join(); }
    } removal_join_guard{rm_thread};
    auto join_removal = [&]() -> bool {
        if (rm_thread.joinable()) rm_thread.join();
        if (rm_terminal_error)
            FailIoTerminal(rm_terminal_error, "compaction-eager-removal");
        return !rm_failed.load(std::memory_order_acquire);
    };

    std::string current_sstable_segment_id;
    {
        std::ostringstream oss;
        oss << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
        current_sstable_segment_id = oss.str();
    }

    // Segment-append batching: per-key appends took a (sharded) lock plus a
    // string-keyed map lookup for every merged key. Buffer locally, flush in
    // bulk — always BEFORE the segment is Taken at rotation/end.
    std::vector<uint64_t> seg_hash_buf;
    if (trl_map != nullptr) seg_hash_buf.reserve(65536);
    const size_t rm_mask_bytes = (flip_input_numbers.size() + 7) / 8;
    std::vector<uint8_t> seg_rm_mask_buf;
    if (eager_supersede) seg_rm_mask_buf.reserve(65536 * rm_mask_bytes);

    // Fresh in-band relocation journal.  It is deliberately independent of
    // the abandoned eager-supersession queues above: one slice is sealed only
    // after its final record byte has been handed to the output writer, and a
    // slice is consumed only after every chunk covering it is readable through
    // a published metadata snapshot.
    const bool inline_relocation = inline_routes != nullptr;
    const size_t inline_mask_bytes = inline_relocation
        ? inline_routes->mask_bytes : 0;
    std::vector<uint64_t> inline_hash_buffer;
    std::vector<uint8_t> inline_mask_buffer;
    std::vector<InlineRouteSlice> inline_slices;
    std::unique_ptr<detail::StreamingRouteProducerBuffer> streaming_journal;
    uint64_t inline_buffer_end_page = 0;
    if (inline_relocation) {
        if (inline_part >= inline_routes->parts.size() ||
            inline_routes->map != trl_map || inline_mask_bytes == 0) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: invalid in-band route transfer shape"
                          << std::endl;
            });
            std::abort();
        }
        if (inline_routes->streaming) {
            streaming_journal = std::make_unique<detail::StreamingRouteProducerBuffer>(
                inline_mask_bytes, [inline_routes, inline_part](uint8_t* records, size_t count) {
                    ScatterStreamingProducerBlock(*inline_routes, inline_part, records, count);
                });
        }
    }
    auto reserve_inline_buffer = [&]() {
        if (!inline_relocation || inline_hash_buffer.capacity() != 0) return;
        if (inline_routes->producer_slice_records == 0) std::abort();
        const uint64_t requested =
            static_cast<uint64_t>(inline_routes->producer_slice_records) *
            (sizeof(uint64_t) + inline_mask_bytes);
        std::unique_lock<std::mutex> lock(inline_routes->route_mutex);
        WaitForInlineJournalBudgetLocked(*inline_routes, lock, requested);
        inline_hash_buffer.reserve(inline_routes->producer_slice_records);
        inline_mask_buffer.reserve(
            inline_routes->producer_slice_records * inline_mask_bytes);
        const uint64_t bytes =
            inline_hash_buffer.capacity() * sizeof(uint64_t) +
            inline_mask_buffer.capacity() * sizeof(uint8_t);
        inline_routes->journal_bytes.fetch_add(bytes,
                                                std::memory_order_relaxed);
        AccountInlineRouteScratch(inline_routes, bytes);
        UpdateInlinePeak(inline_routes->peak_journal_bytes,
                         inline_routes->journal_bytes.load(
                             std::memory_order_relaxed));
        UpdateInlinePeak(inline_routes->peak_total_route_bytes,
                         inline_routes->journal_bytes.load(
                             std::memory_order_relaxed));
    };
    auto seal_inline_slice = [&](uint64_t end_page) {
        if (!inline_relocation || inline_hash_buffer.empty()) return;
        InlineRouteSlice slice;
        slice.hashes = std::move(inline_hash_buffer);
        slice.masks = std::move(inline_mask_buffer);
        slice.end_page = end_page;
        inline_slices.push_back(std::move(slice));
        inline_hash_buffer = {};
        inline_mask_buffer = {};
    };
    auto relocate_inline_frontier = [&](uint64_t route_end_page,
                                        uint64_t readable_end_page,
                                        bool final_frontier) {
        if (!inline_relocation) return;

        // Publish the complete readable union first.  No route inserted below
        // can name an output page absent from this snapshot.
        uint64_t published_end_page = 0;
        const bool trace_publication = PhaseTrace::Enabled();
        // A waiting producer keeps these vectors and callback locals stable.
        // The elected producer applies every already-pending prefix, then
        // builds/publishes their union once. Only that leader touches parts;
        // no queue lock is held during metadata work or DB publication.
        inline_routes->publication.Run([&] {
            auto& part = inline_routes->parts[inline_part];
            const uint64_t safe_fence_end = final_frontier
                ? UINT64_MAX
                : std::min({route_end_page, history_group_start_page,
                           readable_end_page == 0 ? uint64_t{0}
                                                  : readable_end_page - 1});
            const size_t chunk_count = final_frontier
                ? chunk_objects.size()
                : static_cast<size_t>(std::upper_bound(
                      chunk_objects.begin(), chunk_objects.end(), safe_fence_end,
                      [](uint64_t end, const ChunkEntry& chunk) {
                          return end < chunk.end_page_index;
                      }) - chunk_objects.begin());
            part.chunks.assign(chunk_objects.begin(),
                               chunk_objects.begin() +
                                   static_cast<ptrdiff_t>(chunk_count));
            const size_t separator_count = chunk_count == 0 ? 0 : chunk_count - 1;
            part.separators.assign(
                chunk_seps.begin(),
                chunk_seps.begin() + static_cast<ptrdiff_t>(
                    std::min(separator_count, chunk_seps.size())));
            part.sstable_ids = sstable_ids_created;
            part.valid_pages = output_valid_pages;
            part.first_key = out.first_key;
            part.has_point_deletions = out.has_point_deletions;
            part.has_multi_versions = out.has_multi_versions;
            part.has_merge_operands = out.has_merge_operands;
            part.point_max_seq = out.point_max_seq;
            part.last_key = final_frontier ? out.last_key : chunk_count == 0
                ? std::vector<uint8_t>{}
                : chunk_last_keys[chunk_count - 1];
            part.any = chunk_count != 0 || (final_frontier && out.keys_consumed != 0);
            if (!part.chunks.empty()) published_end_page = part.chunks.back().end_page_index;
        }, [&] {
            auto snapshot = BuildInlineRouteSnapshot(*inline_routes);
            if (snapshot.published_key_ranges.empty()) return;
            inline_routes->publish(std::move(snapshot));
            if (current_io_retry_context != nullptr)
                current_io_retry_context->NotifyForTesting("compaction-stream-frontier-published");
            // Finish read visibility before any included producer may flush
            // its journal and advance its own routing frontier. This can wait
            // for TRL readers, so it runs outside both queue and DB locks.
            if (!inline_routes->output_readable.exchange(
                    true, std::memory_order_acq_rel)) {
                const auto enable_begin = trace_publication
                    ? std::chrono::steady_clock::now()
                    : std::chrono::steady_clock::time_point{};
                trl_map->SetValueReadSuppressed(inline_routes->output_value, false);
                if (trace_publication)
                    inline_routes->publish_enable_ns += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - enable_begin).count());
            }
        });

        if (streaming_journal) {
            streaming_journal->Flush();
            const uint64_t base = first_sstable_id * 16384ULL;
            PublishStreamingFrontier(*inline_routes, inline_part,
                published_end_page > base ? published_end_page - base : 0,
                final_frontier);
            inline_routes->frontiers.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        size_t eligible = 0;
        size_t output_count = 0;
        while (eligible < inline_slices.size() &&
               (final_frontier ||
                inline_slices[eligible].end_page <= route_end_page)) {
            output_count += inline_slices[eligible].hashes.size();
            ++eligible;
        }
        if (eligible == 0) return;
        ScatterInlineSlices(*inline_routes, inline_slices, eligible);
        out.keys_flipped += output_count;
        inline_routes->frontiers.fetch_add(1, std::memory_order_relaxed);
        inline_slices.erase(inline_slices.begin(),
                            inline_slices.begin() +
                                static_cast<ptrdiff_t>(eligible));
    };
    // Relabel mode only: the subset of this batch's keys that need an actual route insert
    // (i.e. the resident bottom run did NOT already carry them). Kept separate from
    // seg_hash_buf because the .trl segment must still list EVERY output key -- it is the
    // output's on-disk hash list, not a route-flip set.
    std::vector<uint64_t> flip_hash_buf;
    if (trl_map != nullptr && resident_input_idx >= 0) {
        flip_hash_buf.reserve(65536);
    }
    std::vector<uint64_t> resident_refresh_buf;
    if (trl_map != nullptr && refresh_resident_routes)
        resident_refresh_buf.reserve(65536);
    std::vector<std::vector<uint64_t>> source_refresh_bufs(input_runs.size());
    std::vector<uint8_t> source_refresh_enabled(input_runs.size(), 0);
    if (refresh_source_values != nullptr) {
        for (size_t i = 0; i < input_runs.size() && i < flip_input_numbers.size(); ++i) {
            if (i < routed_inputs.size() && routed_inputs[i] &&
                std::find(refresh_source_values->begin(), refresh_source_values->end(),
                          flip_input_numbers[i]) != refresh_source_values->end()) {
                source_refresh_enabled[i] = 1;
                source_refresh_bufs[i].reserve(65536);
            }
        }
    }
    // WHICH ID THE BODY'S INSERTS CARRY.
    //   normal:  the output id -- routes point at the new run as they are created.
    //   relabel: the RESIDENT's id, i.e. the level that is about to BECOME the output at
    //            commit. Inserting under the output id would be a route-loss bug:
    //            LevelForValue(output) resolves to the SPARE level during the body, and the
    //            commit-time swap hands the spare the retired id -- so every non-resident
    //            key would end up labelled with a deleted run.
    //            Under the resident's id these entries join the very level the relabel
    //            retargets, so resident and non-resident keys flip together in one step.
    //            In the window before that they name a run that does not hold them: a
    //            benign FALSE POSITIVE under the established superset envelope (the key is
    //            still reachable through its graded input, which is not deleted until after
    //            the relabel), never a transient absence.
    // REPLACE MODE REMOVED. Wiping a chunk on first touch deleted routes before their
    // replacements arrived (the merge streams ~8M-hash batches; the first batch to reach a
    // chunk re-added only its own share), which is a direct insert-before-remove violation.
    // MEASURED: miss=108 transient misses and a 3.70x entry LEAK (99.8M entries vs 26.9M
    // on-disk KVs) -- caught by the entries==disk-KV invariant, invisible to the sweeps.
    // Duplicate collapse belongs to the existing remove path (Compact), not to wiping.
    const bool replace_mode = false;
    // In relabel mode newcomers stage in the empty spare under the future
    // output id. That pending value is not readable before registration, so
    // it cannot generate wrong-resident probes. Commit structurally splices
    // the spare into the retained resident level before the O(1) relabel.
    const bool append_new_generation = false;
    // A retained bottom generation is the output's routing container.  Newcomers
    // join that same physical level under its current identity, then the whole
    // level changes identity at commit.  Their graded-source routes remain live
    // until then, so the temporary resident probe is only a false positive.
    // Inline-flip staging: insert-before-remove per 8M-hash batch (see
    // flush_seg_hashes). 64MB cap per partition.
    constexpr size_t kInlineFlipBatch = 8u << 20;
    std::vector<uint64_t> flip_buf;
    // INSERT ONLY, ASYNC. Removing in here was unsound and the ladder caught
    // it (259 unrecovered read misses in one 100M churn): hash-driven removal
    // is lookahead-lossy, so a removed hash can take an ALIASED key's input
    // route -- and with interleaved batches that victim may not have its
    // output route yet. The insert-before-remove invariant is per ALIAS
    // CLASS, not per key: ALL inserts must precede ANY remove. Inserts alone
    // only ADD routes, so they are safe to overlap the body; the remove pass
    // stays offline (CompactRuns), after every insert has landed.
    //
    // ASYNC: wait-site attribution showed the body is ~96% waits on three
    // INDEPENDENT resources serialized on one thread -- input reads (refill),
    // output-write backpressure (acquire), and this flip. Running the flip's
    // PutHashBatch on a worker overlaps it with both IO waits. Bound: ONE
    // batch in flight (join before launching the next), so the transient is
    // <= 2 x 64MB per partition and memory stays the same order as before.
    // A worker failure is recorded and fails the merge at the next join --
    // missing output routes would otherwise become reader misses.
    std::thread flip_thread;
    std::vector<uint64_t> flip_inflight;
    std::atomic<bool> flip_failed{false};
    int flip_terminal_error = 0; // written by the worker, read only after join
    double flip_worker_s = 0;  // wall time inside PutHashBatch on the worker
    struct FlipJoinGuard {    // error paths must never leak a joinable thread
        std::thread& t;
        ~FlipJoinGuard() { if (t.joinable()) t.join(); }
    } flip_join_guard{flip_thread};
    auto join_flip = [&]() -> bool {
        if (flip_thread.joinable()) {
            const auto tj0 = std::chrono::steady_clock::now();
            flip_thread.join();
            out.t_flip += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - tj0).count();
        }
        if (flip_terminal_error)
            FailIoTerminal(flip_terminal_error, "compaction-inline-flip");
        return !flip_failed.load(std::memory_order_acquire);
    };
    auto do_flip = [&]() -> bool {
        if (trl_map == nullptr || flip_input_numbers.empty() || flip_buf.empty())
            return true;
        if (!join_flip()) { flip_buf.clear(); return false; }
        flip_inflight = std::move(flip_buf);
        flip_buf.clear();
        out.keys_flipped += flip_inflight.size();
        flip_thread = std::thread([trl_map, &flip_inflight, flip_output_num,
                                   replace_mode, append_new_generation,
                                   &flip_failed, &flip_worker_s, &flip_terminal_error,
                                   mutation_retry_context]() {
            DiagnosticScope diagnostics(trl_map->Diagnostics());
            const auto tw0 = std::chrono::steady_clock::now();
            try {
                if (!flip_inflight.empty()) {
                    trl_map->PutHashBatch(flip_inflight.data(), flip_inflight.size(),
                                          flip_output_num, std::string(), replace_mode,
                                          append_new_generation);
                }
            } catch (const IoShutdownError& failure) {
                // The audited observer Get precedes PutHashBatch's manual
                // mutation owners. Its read pins/locks have already unwound.
                // Generic mutation exceptions remain a separate policy batch.
                flip_terminal_error = failure.code().value();
                if (mutation_retry_context) {
                    mutation_retry_context->BeginFailure(flip_terminal_error);
                }
                flip_failed.store(true, std::memory_order_release);
            } catch (const std::exception& e) {
                // A TRLMap insert of in-memory hashes cannot environmentally
                // fail; an exception here is a violated invariant. Missing
                // output routes would otherwise become reader misses.
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: inline flip threw: " << e.what()
                              << std::endl;
                });
                std::abort();
            }
            flip_worker_s += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - tw0).count();
        });
        return true;
    };
    auto flush_resident_refresh = [&]() {
        if (!refresh_resident_routes || resident_refresh_buf.empty()) return;
        std::sort(resident_refresh_buf.begin(), resident_refresh_buf.end());
        if (!trl_map->RefreshRoutesByHashBatch(
                resident_refresh_buf.data(), resident_refresh_buf.size(),
                flip_output_num)) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: resident width refresh lost correspondence"
                          << std::endl;
            });
            std::abort();
        }
        resident_refresh_buf.clear();
    };
    auto flush_source_refresh = [&]() {
        for (size_t i = 0; i < source_refresh_bufs.size(); ++i) {
            auto& hashes = source_refresh_bufs[i];
            if (hashes.empty()) continue;
            std::sort(hashes.begin(), hashes.end());
            if (!trl_map->RefreshRoutesByHashBatch(
                    hashes.data(), hashes.size(), flip_input_numbers[i])) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: source width refresh lost correspondence"
                              << std::endl;
                });
                std::abort();
            }
            hashes.clear();
        }
    };
    auto flush_seg_hashes = [&]() {
        // Reclaimed keys have source routes to refresh/retire but no output
        // witness. Drain at the consumed-key cadence even for empty output.
        flush_resident_refresh();
        flush_source_refresh();
        if (trl_map != nullptr && !seg_hash_buf.empty()) {
            if (emit_trl_segments) {
                trl_map->AppendHashesToSegment(seg_hash_buf.data(), seg_hash_buf.size(),
                                               current_sstable_segment_id);
            }
            // INLINE ROUTE FLIP (arch v2 4b): stage this batch's output-route
            // INSERTS; do_flip runs them (async) at the 8M-hash consolidation
            // bound, NOT per 65k -- a batch's hashes span the whole level, so
            // every PutHashBatch call pays the dense-rebuild fixed cost in
            // every touched chunk (per-65k flips measured 20M merge body
            // 5.4s -> 31.4s). Output-id candidates resolve through
            // pending_merge_inputs_ until the output publishes; input-route
            // REMOVES stay offline in CompactRuns (alias-class invariant --
            // see do_flip). On a partitioned-merge failure the unpartitioned
            // retry re-emits every key: duplicate (hash, output) routes are
            // bounded inflation that heals when the output is itself merged.
            if (!flip_input_numbers.empty()) {
                // In relabel mode the flip set is the NON-RESIDENT keys only (staged
                // separately at emit); otherwise it is every output key, as before.
                if (resident_input_idx >= 0 && !eager_supersede &&
                    !spill_source_provenance && !coalesced_bottom_epoch)
                    flip_buf.insert(flip_buf.end(), flip_hash_buf.begin(),
                                    flip_hash_buf.end());
                else if (!eager_supersede && !spill_source_provenance &&
                         !coalesced_bottom_epoch)
                    flip_buf.insert(flip_buf.end(), seg_hash_buf.begin(), seg_hash_buf.end());
            }
            // EAGER SUPERSESSION: retain every emitted hash plus the exact
            // contributing-input mask, tagged with the current absolute
            // output page. Copied BEFORE the clear below.
            if (eager_supersede) {
                pending_rm.push_back({std::move(seg_hash_buf),
                                      std::move(flip_hash_buf),
                                      std::move(seg_rm_mask_buf),
                                      sstable_id * 16384 + total_pages_written + pages_written});
                seg_hash_buf = {};
                seg_hash_buf.reserve(65536);
                seg_rm_mask_buf = {};
                seg_rm_mask_buf.reserve(65536 * rm_mask_bytes);
            }
            seg_hash_buf.clear();
            seg_rm_mask_buf.clear();
            flip_hash_buf.clear();
            if (flip_buf.size() >= kInlineFlipBatch) do_flip();
        }
    };

    // Close the current chunk at end_page (exclusive, global page index).
    // The ONLY way a ChunkEntry is created: called at the 1024th-valid-page
    // boundary and at end-of-run, unconditionally. Zero accumulated separators
    // is a legitimate single-valid-page chunk (its stream compresses to an
    // empty frame). Invariants hold by construction: every chunk emitted
    // exactly once with its final range; inter-chunk separators = chunks - 1.
    auto close_current_chunk = [&](uint64_t end_page) -> bool {
        std::vector<uint8_t> encoded;
        if (!BuildFenceBlob(separator_acc.data(), separator_acc.size(),
                            static_cast<uint32_t>(num_seps),
                            zstd_compression_level, RestartFenceEnabled(),
                            &encoded))
            FailIoTerminal(EIO, "compaction-fence-codec");
        ChunkEntry entry;
        entry.start_page_index = chunk_start_page;
        entry.end_page_index = end_page;
        // The page at end_page can begin with this chunk's final value tail
        // before the successor chunk's first key. Intermediate snapshots may
        // expose it only after that page is durable; the seal logic below
        // filters any chunk whose one-page continuation is not sealed yet.
        entry.readable_end_page_index = end_page + 1;
        entry.num_separators = static_cast<uint32_t>(num_seps);
        entry.compressed_data = std::move(encoded);
        chunk_objects.push_back(std::move(entry));
        // last_key is the final key in the chunk being closed: this callback
        // runs immediately before the first page of the successor chunk is
        // populated. It is therefore the exact readable key frontier.
        closed_last_key = last_key;
        chunk_last_keys.push_back(closed_last_key);
        chunk_start_page = end_page;
        separator_acc.clear();
        num_seps = 0;
        return true;
    };

    // K-way merge loop (mirror flush, but with readers and the deferred
    // route-flip's segment append instead of Put). No per-key vector copies:
    // the min is tracked by cursor index and compared by reference, cursors
    // holding the winning key are recorded as INDICES in the same pass (the
    // advancement loop then needs no key comparisons — comparing against a
    // reference there would read keys the loop itself is overwriting), and
    // key/value alias the winner's buffers, valid until that advancement.
    std::vector<size_t> matched_cursors;
    matched_cursors.reserve(cursors.size());
    // Extra readers in a fused merge must not turn the saved intermediate
    // rewrite into an O(fan-in) key-selection bottleneck. Ordinary small merges
    // retain their one-pass selector. The tournament stores only cursor IDs
    // and exact tie masks, not another copy of any record.
    const bool use_tournament = reader_chunk_bytes != 0 &&
        cursors.size() > 8 && cursors.size() <= 64;
    detail::MergeCursorTournament tournament;
    auto compare_cursors = [&](size_t a, size_t b) {
        return CompareCursorKeys(cursors[a], cursors[b]);
    };
    if (use_tournament)
        tournament.Reset(cursors.size(),
            [&](size_t i) { return cursors[i].has_current; }, compare_cursors);
    const VersionRetention latest_only;
    VersionRetention::Cursor versions(retention ? *retention : latest_only);
    std::vector<uint8_t> filtered_value;
    // The emitter owns no record bytes. Build its partition-wide reference
    // state once; the selected input is explicit and remains live until this
    // synchronous emission has copied every slice into writer-owned pages.
    const auto emit_version = [&](size_t winner_idx, MemSpan value, uint64_t sequence,
                                  RecordType type, bool borrowed) -> bool {
        const MemSpan key{out.last_key.data(), static_cast<uint32_t>(out.last_key.size())};
        const bool continues_group = keys_emitted != 0 &&
            key.len == last_key.size() &&
            (key.len == 0 || std::memcmp(key.data, last_key.data(), key.len) == 0);
        out.has_multi_versions |= static_cast<uint32_t>(continues_group);
        out.has_merge_operands |= static_cast<uint32_t>(type == RecordType::kMerge);
        out.point_max_seq = std::max(out.point_max_seq, sequence);
        out.has_point_deletions |= static_cast<uint32_t>(IsDeletion(type));
        ++keys_emitted;

        // A contiguous disk record is already canonically encoded. Copy it
        // directly from the current reader chunk into the existing output
        // pages, avoiding both cursor payload copies and the kv_buf rebuild.
        // When the format/base changes, only the header needs rebuilding.
        // Keep the existing key/value owners and copy their bytes directly to
        // output pages, as the flush writer does. This also covers memory,
        // cross-refill, and transformed records: their owners remain alive
        // throughout emit_version. No input cursor advances until emission
        // returns. Async writes own OUTPUT buffers, never these source slices.
        const auto& disk_record = cursors[winner_idx].disk_record;
        struct ByteSlice {
            const uint8_t* data;
            size_t size;
        };
        std::array<ByteSlice, 5> record;
        size_t record_slices = 2;
        // Construct the header only on the re-encoding path, and keep it
        // alive across page-buffer handoffs until all slices are consumed.
        std::optional<EncodedRecordHeader> header;
        size_t kv_size = 0;
        if (borrowed && !cursors[winner_idx].IsMemory() && disk_record.IsBorrowed() &&
            input_runs[winner_idx].record_format == output_record_format &&
            (output_record_format == kLegacyRecordFormat ||
             input_runs[winner_idx].record_base_seq == output_record_base_seq)) {
            kv_size = disk_record.encoded_size;
            record[1] = {disk_record.encoded_data, kv_size};
        } else {
            header.emplace();
            if (!header->Encode(output_record_format, output_record_base_seq,
                               key.len, value.len, sequence,
                               type)) {
                error = std::make_error_code(std::errc::illegal_byte_sequence);
                FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
            }
            const size_t key_varint_size = header->key_length_bytes;
            const size_t value_varint_size = header->metadata_bytes;
            kv_size = key_varint_size + value_varint_size + key.len + value.len;
            record[1] = {header->key_length.data(), key_varint_size};
            record[2] = {key.data, key.len};
            record[3] = {header->metadata.data(), value_varint_size};
            record[4] = {value.data, value.len};
            record_slices = record.size();
        }

        // Defer the page header/fence event until optional tail padding has
        // sealed the prior page and advanced the writer to the next one.
        auto begin_record = [&]() -> bool {
        if (ovp_acc[pages_written] == 0) {
            size_t offset = last_byte_pos % kPageSize;
            WriteRecordPageHeader(output_buffer + last_byte_pos - offset,
                                  static_cast<uint16_t>(offset), continues_group);
            if (keys_emitted > 1) {
                size_t diff_depth = 0;
                size_t min_len = std::min<size_t>(key.len, last_key.size());
                while (diff_depth < min_len && key.data[diff_depth] == last_key[diff_depth])
                    diff_depth++;
                const size_t separator_size = continues_group ? key.len : diff_depth + 1;
                std::vector<uint8_t> separator;
                if (separator_size != 0)
                    separator.assign(key.data, key.data + separator_size);
                if (std::getenv("AXIOM_CHUNK_TRACE") && chunk_valid_pages >= chunk_num_pages) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                "[chunk-trace] event: cvp=%llu cnp=%zu global=%llu sst=%llu total=%zu pw=%zu num_seps=%zu\n",
                                (unsigned long long)chunk_valid_pages, chunk_num_pages,
                                (unsigned long long)(sstable_id * 16384 + total_pages_written + pages_written),
                                (unsigned long long)sstable_id, (size_t)total_pages_written, (size_t)pages_written,
                                (size_t)num_seps);
                    });
                }
                if (chunk_valid_pages == chunk_num_pages) {
                    // This page begins a NEW chunk; the boundary separator IS the
                    // inter-chunk separator, by definition.
                    if (!close_current_chunk(sstable_id * 16384 + total_pages_written + pages_written)) {
                        error = std::make_error_code(std::errc::invalid_argument);
                        FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                    }
                    chunk_seps.push_back(std::move(separator));
                    chunk_valid_pages = 0;
                } else {
                    size_t separator_varint_size = VarintSize(separator.size());
                    size_t old_size = separator_acc.size();
                    separator_acc.resize(old_size + separator_varint_size + separator.size());
                    EncodeVarint(separator_acc.data() + old_size, separator_varint_size, separator.size());
                    if (separator.size() != 0)
                        std::memcpy(separator_acc.data() + old_size + separator_varint_size,
                                    separator.data(), separator.size());
                    num_seps++;
                }
            }
            chunk_valid_pages++;
        }
        ovp_acc[pages_written] = 1;
        last_key.assign(key.data, key.data + key.len);
        return true;
        };

        const size_t page_offset = last_byte_pos % kPageSize;
        const size_t remaining = kChecksummedPageEnd - page_offset;
        const size_t padding =
            align_small_records && kv_size <= kChecksummedPagePayload &&
                    page_offset > 2 && remaining < kv_size
                ? remaining
                : 0;
        static constexpr std::array<uint8_t, kPageSize> kZeroPadding{};
        record[0] = {kZeroPadding.data(), padding};
        size_t slice_index = 0;
        size_t slice_written = 0;
        bool record_begun = false;
        while (slice_index < record_slices) {
            if (slice_index == 1 && !record_begun) {
                if (!begin_record()) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                record_begun = true;
            }
            const ByteSlice& slice = record[slice_index];
            if (slice_written == slice.size) {
                ++slice_index;
                slice_written = 0;
                continue;
            }
            size_t rem_in_page = kChecksummedPageEnd - (last_byte_pos % kPageSize);
            size_t to_copy;
            if (slice_index == 1 && slice_written == 0 &&
                record_slices == record.size() && kv_size <= rem_in_page) {
                // A rebased record that fits in this page still needs only
                // one page/buffer boundary update. Copy its parts directly
                // without running that bookkeeping once per small fragment.
                size_t offset = last_byte_pos;
                for (size_t i = 1; i < record_slices; ++i) {
                    if (record[i].size != 0) {
                        std::memcpy(output_buffer + offset, record[i].data, record[i].size);
                        offset += record[i].size;
                    }
                }
                to_copy = kv_size;
                slice_index = record_slices;
            } else {
                to_copy = std::min(rem_in_page, slice.size - slice_written);
                std::memcpy(output_buffer + last_byte_pos,
                            slice.data + slice_written, to_copy);
                slice_written += to_copy;
            }
            last_byte_pos += to_copy;
            if (last_byte_pos % kPageSize == kChecksummedPageEnd) {
                FinalizeRecordPage(output_buffer + last_byte_pos - kChecksummedPageEnd);
                last_byte_pos += kPageSize - kChecksummedPageEnd;
                ++pages_written;
            }

            if (pages_written == pages_before_flush) {
                // Hand off and take a fresh buffer; blocks only when every
                // pooled buffer is still in flight. Errors surface at the next
                // Drain(), which always precedes an fsync or a publish.
                page_writer.Submit(sstable_fd, output_buffer, buffer_size);
                {
                    const auto ta0 = std::chrono::steady_clock::now();
                    output_buffer = page_writer.Acquire();  // already zeroed
                    out.t_acquire += std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - ta0).count();
                }
                for (size_t i = 0; i < pages_before_flush; i += 8) {
                    uint8_t vp = 0;
                    if (ovp_acc[i] != 0) vp |= (1 << 0);
                    if (ovp_acc[i + 1] != 0) vp |= (1 << 1);
                    if (ovp_acc[i + 2] != 0) vp |= (1 << 2);
                    if (ovp_acc[i + 3] != 0) vp |= (1 << 3);
                    if (ovp_acc[i + 4] != 0) vp |= (1 << 4);
                    if (ovp_acc[i + 5] != 0) vp |= (1 << 5);
                    if (ovp_acc[i + 6] != 0) vp |= (1 << 6);
                    if (ovp_acc[i + 7] != 0) vp |= (1 << 7);
                    output_valid_pages.push_back(vp);
                }
                std::memset(ovp_acc.data(), 0, ovp_acc.size());
                last_byte_pos = 0;
                pages_written = 0;
                total_pages_written += pages_before_flush;
            }
            last_byte_pos += 2 * (last_byte_pos % kPageSize == 0 ? 1 : 0);

            if (total_pages_written == 16384) {
                // Every queued page must land before this file is synced+closed.
                const auto td0 = std::chrono::steady_clock::now();
                if (int de = page_writer.Drain(); de != 0) {
            if (current_io_retry_context != nullptr) current_io_retry_context->ThrowIfFailed();
                    // The writer worker blocks-and-retries environmental
                    // refusals internally; a surfaced errno is a bug.
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                        log << "[compaction] FATAL: async writer surfaced errno="
                                  << de << std::endl;
                    });
                    FailIoTerminal(de ? de : EIO, "compaction-writer-drain");
                }
                const auto td1 = std::chrono::steady_clock::now();
                out.t_drain += std::chrono::duration<double>(td1 - td0).count();
                detail::SyncUnreplayableFile(sstable_fd, "sst-fsync");
                const auto td2 = std::chrono::steady_clock::now();
                out.t_fsync += std::chrono::duration<double>(td2 - td1).count();
                flush_seg_hashes();
                const auto td3 = std::chrono::steady_clock::now();
                if (emit_trl_segments) {
                    if (!WriteSstableTrlSegment(
                            trl_map, data_directory, current_sstable_segment_id,
                            zstd_compression_level, error, current_io_retry_context)) {
                        FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                    }
                }
                out.t_trlseg += std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - td3).count();
                axiom::storage::close(std::exchange(sstable_fd, -1));
                // ── EAGER SUPERSESSION at the seal (seal -> publish -> remove) ──
                // The just-sealed file is durable and closed; sstable_id still
                // names it. Ordering inside this block is the correctness law:
                //  1. FLIP first: a batch's new-generation INSERT rides flip_buf
                //     to the async 8M-bound flip, so a sealed batch may not be
                //     inserted yet — removing its old routes then would leave a
                //     key with NO route. Force the flip and join it.
                //  2. PUBLISH the union snapshot (fences through the frontier),
                //     so the new routes lead to readable data.
                //  3. REMOVE old-generation routes for batches wholly behind
                //     the frontier. Each hash is scoped only to the input
                //     cursor values that actually contributed that key.
                // Publishing every 64MiB SST was correct but over-fine: four
                // partitions repeatedly serialized snapshot construction and
                // dense removal, making a 20M shallow merge 2.5x slower.  A
                // four-SST (256MiB) frontier bounds aggregate lag near 10M
                // routes at P=4 while amortizing that fixed work fourfold.
                const bool eager_frontier = eager_supersede &&
                    (sstable_ids_created.size() % EagerSupersedeSstQuantum() == 0);
                const bool durable_frontier = on_durable_seal != nullptr &&
                    seal_shared != nullptr &&
                    // A bottom epoch is already the bounded durable unit.
                    // Rewriting the growing run image every fixed number of
                    // SSTs inside that epoch would make metadata traffic
                    // quadratic as the bottom grows. Its final frontier below
                    // publishes exactly once; eight epochs therefore retain
                    // linear metadata work and 1/8-fold recovery granularity.
                    bottom_epoch_routes == nullptr &&
                    (sstable_ids_created.size() % DurableFragmentSstQuantum() == 0);
                if (durable_frontier) {
                    BucketMetadata snap;
                    std::vector<size_t> source_progress;
                    source_progress.reserve(cursors.size());
                    for (size_t i = 0; i < cursors.size(); ++i) {
                        if (cursors[i].IsMemory()) {
                            source_progress.push_back(0);
                            continue;
                        }
                        const size_t local = cursors[i].has_current
                            ? cursors[i].reader->GetLastRecordSstIndex()
                            : input_runs[i].sst_paths.size();
                        source_progress.push_back(
                            input_runs[i].source_sst_begin + local);
                    }
                    std::lock_guard<std::mutex> lk(seal_shared->mu);
                    auto& pp = seal_shared->parts[seal_part];
                    const uint64_t frontier = (sstable_id + 1) * 16384ULL;
                    size_t n_ch = 0;
                    while (n_ch < chunk_objects.size() &&
                           chunk_objects[n_ch].end_page_index < frontier &&
                           chunk_objects[n_ch].end_page_index <= history_group_start_page)
                        ++n_ch;
                    pp.chunks.assign(
                        chunk_objects.begin(),
                        chunk_objects.begin() + static_cast<ptrdiff_t>(n_ch));
                    const size_t n_sep = n_ch > 0 ? n_ch - 1 : 0;
                    pp.seps.assign(
                        chunk_seps.begin(),
                        chunk_seps.begin() + static_cast<ptrdiff_t>(
                            std::min(n_sep, chunk_seps.size())));
                    pp.sstable_ids = sstable_ids_created;
                    pp.valid_pages.assign(
                        output_valid_pages.begin(),
                        output_valid_pages.begin() + static_cast<ptrdiff_t>(
                            std::min<size_t>(
                                output_valid_pages.size(),
                                sstable_ids_created.size() * (16384 / 8))));
                    pp.first_key = out.first_key;
                    pp.has_point_deletions = out.has_point_deletions;
                    pp.has_multi_versions = out.has_multi_versions;
                    pp.has_merge_operands = out.has_merge_operands;
                    pp.point_max_seq = out.point_max_seq;
                    pp.last_key = n_ch == 0
                        ? std::vector<uint8_t>{}
                        : chunk_last_keys[n_ch - 1];
                    pp.any = n_ch > 0;
                    snap = BuildSealSnapshot(*seal_shared);
                    (*on_durable_seal)(std::move(snap), seal_part,
                                       source_progress,
                                       /*part_complete=*/false);
                }
                if (eager_frontier) {
                    // The previous seal's removals have had a full SST write
                    // interval to run. Join only before reusing their buffers;
                    // this pipelines route retirement behind merge output.
                    if (!join_removal()) {
                        error = std::make_error_code(std::errc::io_error);
                        FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                    }
                    const uint64_t frontier = (sstable_id + 1) * 16384ULL;
                    BucketMetadata snap;
                    {
                        std::lock_guard<std::mutex> lk(seal_shared->mu);
                        auto& pp = seal_shared->parts[seal_part];
                        size_t n_ch = 0;
                        while (n_ch < chunk_objects.size() &&
                               chunk_objects[n_ch].end_page_index < frontier &&
                               chunk_objects[n_ch].end_page_index <= history_group_start_page)
                            n_ch++;
                        pp.chunks.assign(chunk_objects.begin(),
                                         chunk_objects.begin() + static_cast<ptrdiff_t>(n_ch));
                        const size_t n_sep = n_ch > 0 ? n_ch - 1 : 0;
                        pp.seps.assign(chunk_seps.begin(),
                                       chunk_seps.begin() +
                                           static_cast<ptrdiff_t>(std::min(n_sep, chunk_seps.size())));
                        pp.sstable_ids = sstable_ids_created;  // ends at the sealed id here
                        pp.valid_pages.assign(
                            output_valid_pages.begin(),
                            output_valid_pages.begin() +
                                static_cast<ptrdiff_t>(std::min<size_t>(
                                    output_valid_pages.size(),
                                    sstable_ids_created.size() * (16384 / 8))));
                        pp.first_key = out.first_key;
                        pp.has_point_deletions = out.has_point_deletions;
                        pp.has_multi_versions = out.has_multi_versions;
                        pp.has_merge_operands = out.has_merge_operands;
                        pp.point_max_seq = out.point_max_seq;
                        // Current last emitted key >= every sealed key and < the
                        // next partition's first key (partitions are key-disjoint),
                        // so it is a valid boundary-separator input for the prefix.
                        pp.last_key = n_ch == 0
                            ? std::vector<uint8_t>{}
                            : chunk_last_keys[n_ch - 1];
                        pp.any = n_ch > 0;
                        snap = BuildSealSnapshot(*seal_shared);
                    }
                    (*on_seal_publish)(std::move(snap));
                    // Fresh output values are write-only until their first
                    // durable metadata snapshot exists.  From this point the
                    // routes already inserted for the sealed prefix are safe
                    // to read; routes slightly ahead of the snapshot are only
                    // benign false candidates because their old source route
                    // remains until its own seal frontier drains.
                    trl_map->SetValueReadSuppressed(flip_output_num, false);
                    // Drain boundary = PUBLISHED coverage, which ends at the last
                    // CLOSED chunk (chunk_start_page), NOT the file frontier.
                    // close_current_chunk fires only when the next chunk's first
                    // page arrives, so the sealed file's last chunk is still open
                    // here and its pages are fence-unaddressable until the next
                    // seal; draining to the frontier removed those keys' old
                    // routes anyway (gate failures 1+2: miss=359, single
                    // candidate, probe clamped inside span [0,48128) with 49152
                    // pages sealed). The open chunk also always holds the KV torn
                    // across the file boundary (~every seal at 96B records),
                    // whose continuation bytes aren't even written yet — so its
                    // keys MUST keep their old routes. Strict <: a batch tagged T
                    // can hold keys on partial page T itself.
                    uint64_t rm_hashes = 0, rm_tag_lo = UINT64_MAX, rm_tag_hi = 0;
                    std::vector<uint64_t> sealed_output_hashes;
                    const size_t rm_first = pending_rm_next;
                    while (pending_rm_next < pending_rm.size() &&
                           pending_rm[pending_rm_next].page_tag <
                               std::min(chunk_start_page, history_group_start_page)) {
                        auto& pr = pending_rm[pending_rm_next];
                        rm_tag_lo = std::min(rm_tag_lo, pr.page_tag);
                        rm_tag_hi = std::max(rm_tag_hi, pr.page_tag);
                        rm_hashes += pr.hashes.size();
                        const auto& publish_hashes = resident_input_idx >= 0
                            ? pr.output_hashes : pr.hashes;
                        sealed_output_hashes.insert(sealed_output_hashes.end(),
                                                    publish_hashes.begin(),
                                                    publish_hashes.end());
                        if (!pr.hashes.empty()) {
                            // Preserve merge provenance. A truncated hash can
                            // alias unrelated keys in several input values;
                            // only a run that actually supplied this key owes
                            // one route instance. Within one value identical
                            // entries are count-interchangeable, including a
                            // deepest single-value level (valueBits == 0).
                            for (size_t hi = 0; hi < pr.hashes.size(); ++hi) {
                                const size_t base = hi * rm_mask_bytes;
                                for (size_t bi = 0; bi < rm_mask_bytes; ++bi) {
                                    uint8_t mask = base + bi < pr.input_masks.size()
                                        ? pr.input_masks[base + bi] : 0;
                                    while (mask != 0) {
                                        const unsigned bit =
                                            static_cast<unsigned>(__builtin_ctz(mask));
                                        mask = static_cast<uint8_t>(mask & (mask - 1));
                                        const size_t vi = bi * 8 + bit;
                                        if (vi < rm_hashes_by_input.size())
                                            rm_hashes_by_input[vi].push_back(pr.hashes[hi]);
                                    }
                                }
                            }
                        }
                        // Drained: free the batch storage now. Retaining it to
                        // merge end held 8B/key of dead hashes plus 8B/key of
                        // consumed masks across the whole fold (~1.4GB at a
                        // 87M-key bottom merge) for no reader.
                        pr.hashes = {};
                        pr.output_hashes = {};
                        pr.input_masks = {};
                        pending_rm_next++;
                    }
                    // Metadata and data are readable before these routes exist;
                    // source routes remain live throughout the insertion. Only
                    // after every sealed output route is visible may removals run.
                    if (!sealed_output_hashes.empty()) {
                        std::sort(sealed_output_hashes.begin(), sealed_output_hashes.end());
                        trl_map->PutHashBatch(sealed_output_hashes.data(),
                                              sealed_output_hashes.size(),
                                              flip_output_num);
                        out.keys_flipped += sealed_output_hashes.size();
                    }
                    bool have_removals = false;
                    for (const auto& hashes : rm_hashes_by_input)
                        have_removals = have_removals || !hashes.empty();
                    if (have_removals) {
                        rm_hashes_inflight.swap(rm_hashes_by_input);
                        for (auto& hashes : rm_hashes_by_input) hashes.clear();
                        rm_thread = std::thread(
                            [trl_map, &rm_hashes_inflight, &flip_input_numbers,
                             flip_output_num, &rm_failed, &rm_terminal_error,
                             mutation_retry_context]() {
                                DiagnosticScope diagnostics(trl_map->Diagnostics());
                                try {
                                    std::vector<std::vector<uint64_t>> batches;
                                    std::vector<uint16_t> values;
                                    batches.reserve(flip_input_numbers.size());
                                    values.reserve(flip_input_numbers.size());
                                    for (size_t vi = 0;
                                         vi < flip_input_numbers.size(); ++vi) {
                                        if (flip_input_numbers[vi] == flip_output_num ||
                                            rm_hashes_inflight[vi].empty()) continue;
                                        batches.push_back(std::move(rm_hashes_inflight[vi]));
                                        values.push_back(flip_input_numbers[vi]);
                                    }
                                    trl_map->RemoveRoutesByHashBatchesIncremental(
                                        batches, values);
                                } catch (const IoShutdownError& failure) {
                                    rm_terminal_error = failure.code().value();
                                    if (mutation_retry_context) {
                                        mutation_retry_context->BeginFailure(rm_terminal_error);
                                    }
                                    rm_failed.store(true, std::memory_order_release);
                                } catch (...) {
                                    // In-memory route retirement cannot
                                    // environmentally fail; this is a bug.
                                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                                        log << "[tiering] FATAL: eager removal "
                                                     "worker threw" << std::endl;
                                    });
                                    std::abort();
                                }
                            });
                    }
                    if (const char* trace = std::getenv("AXIOM_EAGER_TRACE");
                        trace != nullptr && trace[0] == '1') {
                        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                            struct timespec ts_rm{};
                            clock_gettime(CLOCK_MONOTONIC, &ts_rm);
                            log << "[seal-rm] mono="
                                << (ts_rm.tv_sec + ts_rm.tv_nsec / 1e9)
                                << " out=" << output_bucket_id
                                << " flipnum=" << flip_output_num
                                << " sst=" << sstable_id << " csp=" << chunk_start_page
                                << " frontier=" << frontier
                                << " drained_batches=" << (pending_rm_next - rm_first)
                                << " hashes=" << rm_hashes;
                            if (rm_hashes > 0)
                                log << " tags=[" << rm_tag_lo << "," << rm_tag_hi << "]";
                            log << " pending=" << (pending_rm.size() - pending_rm_next)
                                << " rmvals=[";
                            for (uint16_t v : flip_input_numbers) log << " " << v;
                            log << " ]\n";
                        });
                    }
                    // Drop the drained-husk prefix; only the (quantum-bounded)
                    // undrained tail carries live batches.
                    if (pending_rm_next > 0) {
                        pending_rm.erase(pending_rm.begin(),
                                         pending_rm.begin() +
                                             static_cast<ptrdiff_t>(pending_rm_next));
                        pending_rm_next = 0;
                    }
                }
                if (inline_relocation) {
                    seal_inline_slice(inline_buffer_end_page);
                    // chunk_start_page is the first page not described by a
                    // closed ChunkEntry.  Deferring slices that reach beyond
                    // it keeps straddling records and the open chunk on their
                    // source routes until a later readable frontier.
                    relocate_inline_frontier(
                        chunk_start_page, (sstable_id + 1) * 16384ULL,
                        /*final_frontier=*/false);
                }
                sstable_id++;
                {
                    std::ostringstream oss;
                    oss << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
                    current_sstable_segment_id = oss.str();
                }
                sstable_ids_created.push_back(sstable_id);
                if (max_sstables != 0 && sstable_ids_created.size() > max_sstables) {
                    // Partition overflowed its pre-assigned id block — never
                    // silently spill into a neighbor's ids. Loud abort; the
                    // caller retries unpartitioned.
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                        log << "[tiering] partition id-block OVERFLOW: " << output_bucket_id
                                  << " base=" << first_sstable_id << " block=" << max_sstables << std::endl;
                    });
                    error = std::make_error_code(std::errc::result_out_of_range);
                    FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                }
                std::ostringstream new_sstable_name;
                new_sstable_name << data_directory << "/" << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
                sstable_file_path = new_sstable_name.str();
                sstable_fd = -1;
                for (uint64_t attempt = 0;; ) {
                    if (!InjectIoFailure("sst-open")) {
                        sstable_fd = axiom::storage::open(sstable_file_path.c_str(),
                                          O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                        if (sstable_fd >= 0) break;
                    }
                    const int e_ = errno ? errno : EIO;
                    if (IoErrnoIsBug(e_)) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                            log << "[compaction] FATAL bug-class open errno=" << e_
                                      << " " << sstable_file_path << std::endl;
                        });
                        std::abort();
                    }
                    IoRetryBackoff("sst-open", e_, ++attempt, data_directory.c_str());
                }
                total_pages_written = 0;
                // NOTE: last_key is NOT cleared — the sorted key stream is continuous
                // across sstable rollovers. Clearing it made the first first-key event
                // of each new sstable skip separator/chunk-close logic entirely: the
                // old num_seps trigger then closed chunks one page late per rollover
                // (the original boundary read misses), and a page-count trigger
                // overshoots its equality and never closes again.
            }
        }

        return true;
    };

    while (true) {
        int min_idx = -1;
        matched_cursors.clear();
        if (use_tournament) {
            uint64_t contributors = tournament.MinimumContributors();
            while (contributors != 0) {
                const size_t i = static_cast<size_t>(__builtin_ctzll(contributors));
                if (min_idx == -1) min_idx = static_cast<int>(i);
                matched_cursors.push_back(i);
                contributors &= contributors - 1;
            }
        } else for (size_t i = 0; i < cursors.size(); ++i) {
            if (!cursors[i].has_current) continue;
            const int order = min_idx == -1 ? -1 :
                CompareCursorKeys(cursors[i], cursors[static_cast<size_t>(min_idx)]);
            if (order < 0) {
                min_idx = static_cast<int>(i);
                // A smaller key invalidates every earlier contributor. No
                // cursor advances here, so the retained minimum still aliases
                // stable input storage throughout this one-pass selection.
                matched_cursors.clear();
            }
            if (order <= 0) matched_cursors.push_back(i);
        }
        if (min_idx == -1) break;

        // Partition stop: everything from the upper bound on belongs to the
        // next partition (upper-exclusive; min_key is the smallest live key,
        // so every remaining record is out of range too).
        if (!upper_bound.empty() && CompareCursorBound(cursors[static_cast<size_t>(min_idx)],
                                                       upper_bound_prefix, upper_bound) >= 0) break;
        // Selection already collected exactly the equal-key contributors in
        // ascending cursor order. Keep the independent sequence/rank winner
        // rule below; cursor position alone is not a recency authority.
        size_t winner_idx = matched_cursors.front();
        for (size_t ci : matched_cursors) {
            // Operation sequence is the per-record recency authority. A
            // coalesced physical run spans several logical generations, so
            // its run-wide max sequence can overlap another input's range and
            // must not override the actual record sequence. The run rank is
            // only the deterministic fallback for legacy/equal sequences.
            if (cursors[ci].Sequence() > cursors[winner_idx].Sequence() ||
                (cursors[ci].Sequence() == cursors[winner_idx].Sequence() &&
                 cursors[ci].recency_rank >
                     cursors[winner_idx].recency_rank))
                winner_idx = ci;
        }
        const MemSpan group_key = cursors[winner_idx].Key();
        const auto range_sequence = range_coverage ? range_coverage->CoveringSequence(
            Slice(group_key.data, group_key.len), retention ? retention->OldestReadBefore() : UINT64_MAX)
            : std::optional<uint64_t>{};
        const bool range_discard = range_sequence && *range_sequence > cursors[winner_idx].Sequence();
        const uint64_t winning_sequence = cursors[winner_idx].Sequence();
        RecordType winning_type = cursors[winner_idx].Type();
        MemSpan winning_value = cursors[winner_idx].Value();
        bool filter_changed = false;
        if (!range_discard && winning_type == RecordType::kPut && compaction_filters) {
            const auto decision = compaction_filters->Apply(Slice(group_key.data, group_key.len),
                winning_sequence, output_bottommost, Slice(winning_value.data, winning_value.len),
                &filtered_value, UINT32_MAX);
            if (decision == CompactionFilter::Decision::kRemove) {
                winning_type = RecordType::kDelete; winning_value = {}; filter_changed = true;
            } else if (decision == CompactionFilter::Decision::kChangeValue) {
                winning_value = {filtered_value.data(), static_cast<uint32_t>(filtered_value.size())};
                filter_changed = true;
            }
        }
        const bool discard = range_discard ||
            (IsDeletion(winning_type) &&
             cursors[winner_idx].Sequence() < tombstone_gc_before);
        if (out.keys_consumed++ == 0)
            out.first_key.assign(group_key.data, group_key.data + group_key.len);
        out.last_key.assign(group_key.data, group_key.data + group_key.len);
        const uint64_t consumed_prefix = detail::KeyPrefix8(
            out.last_key.data(), out.last_key.size());
        history_group_start_page = retention
            ? sstable_id * 16384ULL + total_pages_written + pages_written : UINT64_MAX;
        if (range_discard) ++out.range_keys_dropped;
        else if (discard) ++out.tombstones_dropped;

        // ESTIMATOR A: exact overlap with the resident bottom run. One pointer comparison
        // per key over a list already built for dedup, so it costs nothing measurable.
        if (overlap_input_idx >= 0) {
            ++out.keys_seen_for_overlap;
            for (size_t ci : matched_cursors) {
                if (static_cast<int>(ci) == overlap_input_idx) {
                    ++out.keys_overlap_resident;
                    break;
                }
            }
        }

        // Deferred route flipping: the merge writes the .trl hash segment only.
        // Routes keep pointing at the (published, readable) INPUT runs for the
        // whole merge, so reads never hold a reference to the unregistered
        // output — the post-registration sweep below flips them. (The old
        // per-key Compact here put the index temporally AHEAD of the data:
        // measured 0.4->2.7 wasted probes/get across one merge as covered keys
        // fell back to recency walks.)
        uint64_t inline_key_hash = 0;
        bool have_inline_key_hash = false;
        bool inline_route_mutation_required = true;
        if (trl_map != nullptr &&
            (emit_trl_segments || !flip_input_numbers.empty() ||
             refresh_resident_routes || refresh_source_values != nullptr)) {
            const uint64_t out_hash = cursors[winner_idx].IsMemory() && group_key.len != 0
                ? (*cursors[winner_idx].memory)[cursors[winner_idx].memory_pos].hash()
                : trl_map->HashOfKey(group_key.data, group_key.len);
            if (!discard) seg_hash_buf.push_back(out_hash);
            if (inline_relocation) {
                inline_key_hash = out_hash;
                have_inline_key_hash = true;
            }
            if (spill_source_provenance) {
                const size_t domain = out_hash >> (64 - kTransferBucketBits);
                for (size_t ci : matched_cursors) {
                    // Surviving resident keys reuse their route. A reclaimed
                    // group_key has no replacement, so its resident contribution
                    // belongs to the exact source-retirement stream too.
                    if (static_cast<int>(ci) == resident_input_idx && !discard) continue;
                    if (ci >= routed_inputs.size() || !routed_inputs[ci]) continue;
                    DirectScratchBlock& block = source_domain_bufs[domain];
                    size_t& fill = source_domain_fills[domain];
                    const size_t capacity = DirectScratchRecordCapacity(
                        block.size(), sizeof(TransferSourceRecord));
                    if (fill >= capacity) std::abort();
                    const TransferSourceRecord record{
                        out_hash, flip_input_numbers[ci]};
                    std::memcpy(
                        block.data() + sizeof(RouteScratchBlockHeader) +
                            fill * sizeof(record),
                        &record, sizeof(record));
                    ++fill;
                    ++out.source_domain_counts[domain];
                    ++out.source_hash_counts[ci];
                    if (fill == capacity)
                        flush_source_domain(domain);
                }
            }
            if (coalesced_bottom_epoch) {
                const bool mutation_required = discard || BottomRouteMutationRequired(
                    bottom_epoch_routes->refresh_stable_routes,
                    resident_input_idx, matched_cursors, routed_inputs);
                if (mutation_required) {
                    if (bottom_epoch_producer_staging == nullptr)
                        std::abort();
                    const uint64_t write_ns = StageBottomEpochRouteRecord(
                        *bottom_epoch_routes, inline_part,
                        *bottom_epoch_producer_staging, out_hash,
                        matched_cursors, routed_inputs, discard);
                    out.t_route_scratch += write_ns / 1e9;
                } else {
                    ++out.route_relocations_omitted;
                }
            }
            for (size_t ci : matched_cursors) {
                if (ci < source_refresh_enabled.size() && source_refresh_enabled[ci])
                    source_refresh_bufs[ci].push_back(out_hash);
            }
            if (eager_supersede) {
                const size_t mask_base = seg_rm_mask_buf.size();
                seg_rm_mask_buf.resize(mask_base + rm_mask_bytes, 0);
                for (size_t ci : matched_cursors) {
                    if (ci < flip_input_numbers.size() && ci < routed_inputs.size() &&
                        routed_inputs[ci] &&
                        static_cast<int>(ci) != resident_input_idx &&
                        flip_input_numbers[ci] != flip_output_num)
                        seg_rm_mask_buf[mask_base + ci / 8] |=
                            static_cast<uint8_t>(uint8_t{1} << (ci % 8));
                }
            }
            bool resident_contributed = false;
            if (resident_input_idx >= 0) {
                for (size_t ci : matched_cursors) {
                    if (static_cast<int>(ci) == resident_input_idx) {
                        resident_contributed = true;
                        break;
                    }
                }
                if (resident_contributed) {
                    if (!discard) ++out.keys_flipped;
                    if (refresh_resident_routes)
                        resident_refresh_buf.push_back(out_hash);
                } else if (!discard) {
                    flip_hash_buf.push_back(out_hash);   // genuinely new bottom route
                }
            }
            if (inline_relocation) {
                inline_route_mutation_required = discard || BottomRouteMutationRequired(
                    inline_routes->refresh_stable_routes,
                    resident_input_idx, matched_cursors, routed_inputs);
                if (!inline_route_mutation_required)
                    ++out.route_relocations_omitted;
            }
            if (spill_source_provenance && !discard &&
                (resident_input_idx < 0 || !resident_contributed)) {
                const size_t domain = out_hash >> (64 - kTransferBucketBits);
                DirectScratchBlock& block = output_domain_bufs[domain];
                size_t& fill = output_domain_fills[domain];
                const size_t capacity = DirectScratchRecordCapacity(
                    block.size(), sizeof(uint64_t));
                if (fill >= capacity) std::abort();
                std::memcpy(
                    block.data() + sizeof(RouteScratchBlockHeader) +
                        fill * sizeof(uint64_t),
                    &out_hash, sizeof(out_hash));
                ++fill;
                ++out.output_domain_counts[domain];
                ++out.output_hash_count;
                if (fill == capacity)
                    flush_output_domain(domain);
            }
            if (seg_hash_buf.size() >= 65536 || (out.keys_consumed & 65535u) == 0)
                flush_seg_hashes();
        }

        std::shared_ptr<const MergeOperator> merge_operation;
        std::optional<MergeAccumulator> merge;
        std::vector<uint8_t> merged_value;
        uint64_t merge_sequence = 0;
        const auto emit_operand = [&]() {
            const Slice operand = merge->operand();
            const bool emitted = emit_version(winner_idx,
                {reinterpret_cast<const uint8_t*>(operand.data()), static_cast<uint32_t>(operand.size())},
                merge_sequence, RecordType::kMerge, false);
            merge.reset(); merge_operation.reset();
            return emitted;
        };
        const auto finish_merge = [&](const Slice* base, bool* resolved) {
            // Callback failure is a compaction refusal, not data loss. Retain
            // the equivalent operand chain and original base. Hook-enabled
            // ranges have disjoint format-sized SST namespaces for expansion.
            const auto status = merge->Resolve(base, &merged_value);
            *resolved = status.ok();
            if (!status.ok()) return emit_operand();
            MemSpan output{merged_value.data(), static_cast<uint32_t>(merged_value.size())};
            RecordType output_type = RecordType::kPut;
            if (compaction_filters) {
                const auto decision = compaction_filters->Apply(Slice(out.last_key.data(), out.last_key.size()),
                    merge_sequence, output_bottommost, Slice(output.data, output.len), &filtered_value, UINT32_MAX);
                if (decision == CompactionFilter::Decision::kRemove) {
                    output = {}; output_type = RecordType::kDelete;
                } else if (decision == CompactionFilter::Decision::kChangeValue)
                    output = {filtered_value.data(), static_cast<uint32_t>(filtered_value.size())};
            }
            const bool emitted = emit_version(winner_idx,
                output, merge_sequence, output_type, false);
            merge.reset(); merge_operation.reset();
            return emitted;
        };
        if (retention) versions.ResetKey();
        for (;;) {
        const uint64_t version_sequence = cursors[winner_idx].Sequence();
        const bool transformed = filter_changed && version_sequence == winning_sequence;
        const RecordType type = transformed ? winning_type : cursors[winner_idx].Type();
        const bool selected = !discard && (!retention || versions.Keep(version_sequence, type));
        const bool covered = range_sequence && version_sequence < *range_sequence;
        bool consumed_by_merge = false;
        if (merge && (covered || type != RecordType::kMerge)) {
            const auto value = cursors[winner_idx].Value();
            const Slice base(value.data, value.len);
            if (!finish_merge(covered || IsDeletion(type) ? nullptr : &base, &consumed_by_merge)) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
        if (selected && !covered && !consumed_by_merge) {
            const auto value = transformed ? winning_value : cursors[winner_idx].Value();
            if (type == RecordType::kMerge && merge_operators && version_sequence < merge_before) {
                if (!merge) {
                    Slice user_key;
                    merge_operation = merge_operators->Lookup(
                        Slice(out.last_key.data(), out.last_key.size()), &user_key);
                    if (merge_operation) {
                        merge.emplace(*merge_operation, user_key);
                        merge_sequence = version_sequence;
                    }
                }
                if (merge) {
                    const auto status = merge->AddOlder(Slice(value.data, value.len));
                    if (!status.ok()) {
                        if (!merge->empty()) { if (!emit_operand()) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition"); }
                        else { merge.reset(); merge_operation.reset(); }
                        if (!emit_version(winner_idx, value, version_sequence, type, !transformed)) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
                    }
                } else if (!emit_version(winner_idx, value, version_sequence, type, !transformed)) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
            } else if (!emit_version(winner_idx, value, version_sequence, type, !transformed)) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
        if (!retention) break;
        // All contributors were captured before advancing any input, so their
        // routing provenance remains one entry per key. Select the next exact
        // sequence using the existing per-reader cursors, without buffering a
        // key's values or allocating an auxiliary version array.
        size_t next_version = cursors.size();
        for (size_t i : matched_cursors) {
            while (cursors[i].has_current &&
                   CompareCursorBound(cursors[i], consumed_prefix, out.last_key) == 0 &&
                   cursors[i].Sequence() == version_sequence)
                cursors[i].has_current = cursors[i].Advance();
            if (!cursors[i].has_current ||
                CompareCursorBound(cursors[i], consumed_prefix, out.last_key) != 0) continue;
            if (cursors[i].Sequence() > version_sequence) {
                error = std::make_error_code(std::errc::illegal_byte_sequence);
                FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
            }
            if (next_version == cursors.size() ||
                cursors[i].Sequence() > cursors[next_version].Sequence() ||
                (cursors[i].Sequence() == cursors[next_version].Sequence() &&
                 cursors[i].recency_rank > cursors[next_version].recency_rank))
                next_version = i;
        }
        if (next_version == cursors.size()) break;
        winner_idx = next_version;
        }
        if (merge) {
            bool resolved;
            if (!finish_merge(nullptr, &resolved)) FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
        history_group_start_page = UINT64_MAX;

        if (inline_relocation && have_inline_key_hash &&
            inline_route_mutation_required) {
            const uint64_t current_page =
                sstable_id * 16384ULL + total_pages_written + pages_written;
            inline_buffer_end_page = current_page +
                (((last_byte_pos % kPageSize) > 2 || discard) ? 1 : 0);
            uint8_t* mask;
            if (streaming_journal) {
                mask = streaming_journal->Append(inline_key_hash,
                    inline_buffer_end_page - first_sstable_id * 16384ULL);
                ++out.keys_flipped;
            } else {
                reserve_inline_buffer();
                inline_hash_buffer.push_back(inline_key_hash);
                const size_t mask_base = inline_mask_buffer.size();
                inline_mask_buffer.resize(mask_base + inline_mask_bytes, 0);
                mask = inline_mask_buffer.data() + mask_base;
            }
            if (discard) {
                if (!inline_routes->has_discard_bit) std::abort();
                mask[inline_routes->input_values.size() / 8u] |=
                    uint8_t{1} << (inline_routes->input_values.size() % 8u);
            }
            for (size_t cursor_index : matched_cursors) {
                if (cursor_index >= inline_routes->input_values.size() ||
                    cursor_index >= inline_routes->routed_inputs.size() ||
                    !inline_routes->routed_inputs[cursor_index])
                    continue;
                mask[cursor_index / 8] |=
                    static_cast<uint8_t>(uint8_t{1} << (cursor_index % 8));
            }
        }
        if (inline_relocation && !streaming_journal &&
            inline_hash_buffer.size() >=
                inline_routes->producer_slice_records) {
            seal_inline_slice(inline_buffer_end_page);
        }

        // Consume the complete version group in each contributing run. There
        // is one routing contribution per distinct key, including when old
        // snapshot history survived on disk. out.last_key is an owned copy;
        // key/value above alias reader buffers invalidated by Advance().
        for (size_t mi = 0; mi < matched_cursors.size(); ++mi) {
            const size_t i = matched_cursors[mi];
            if (!retention) do {
                cursors[i].has_current = cursors[i].Advance();
            } while (cursors[i].has_current &&
                     CompareCursorBound(cursors[i], consumed_prefix, out.last_key) == 0);
            if (use_tournament)
                tournament.Update(i, cursors[i].has_current, compare_cursors);
            // NOTE: input ssts are NOT unlinked mid-merge. Progressive
            // unlinking deleted a key's input data before the output was
            // registered -- readable NOWHERE for the merge's remaining
            // duration (measured: merge-length read-visibility holes under
            // churn; fallbacks can't help when the files are gone). All input
            // files are deleted at commit, after the output is registered and
            // published -- the same ordering the markers and metadata follow.
            // Trade: inputs+output coexist on disk during a merge (standard
            // LSM transient space amplification).
        }
    }

    for (const auto& cursor : cursors) {
        if (cursor.reader && cursor.reader->Status()) {
            error = cursor.reader->Status();
            FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
    }

    // Close the final chunk unconditionally: a chunk exists from its first valid
    // page, and zero accumulated separators is a legitimate single-page chunk.
    // (The old guarded emit + end_page fixup silently folded a zero-separator
    // final chunk into its predecessor, losing the boundary separator — the
    // fence off-by-one behind the 10M-scale read misses.)
    size_t actual_pages = (last_byte_pos + kPageSize - 1) / kPageSize;
    if (chunk_valid_pages > 0) {
        if (!close_current_chunk(sstable_id * 16384 + total_pages_written + actual_pages)) {
            error = std::make_error_code(std::errc::invalid_argument);
            FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
        // The partition is complete, so its final chunk has no successor-page
        // tail. Keep its exact physical extent instead of naming a nonexistent
        // guard page.
        chunk_objects.back().readable_end_page_index =
            chunk_objects.back().end_page_index;
    }
    if (actual_pages > 0) {
        FinalizeRecordPage(output_buffer + (actual_pages - 1) * kPageSize);
        size_t bytes_to_write_final = actual_pages * kPageSize;  // block-aligned
        page_writer.Submit(sstable_fd, output_buffer, bytes_to_write_final);
        output_buffer = nullptr;  // owned by the writer from here
        const auto tfd0 = std::chrono::steady_clock::now();
        if (int de = page_writer.Drain(); de != 0) {
            if (current_io_retry_context != nullptr) current_io_retry_context->ThrowIfFailed();
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[compaction] FATAL: async writer surfaced errno=" << de
                          << std::endl;
            });
            FailIoTerminal(de ? de : EIO, "compaction-writer-drain");
        }
        out.t_drain += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - tfd0).count();
        size_t pages_to_pack = ((actual_pages + 7) / 8) * 8;
        for (size_t i = 0; i < pages_to_pack; i += 8) {
            uint8_t vp = 0;
            if (i < ovp_acc.size() && ovp_acc[i] != 0) vp |= (1 << 0);
            if (i + 1 < ovp_acc.size() && ovp_acc[i + 1] != 0) vp |= (1 << 1);
            if (i + 2 < ovp_acc.size() && ovp_acc[i + 2] != 0) vp |= (1 << 2);
            if (i + 3 < ovp_acc.size() && ovp_acc[i + 3] != 0) vp |= (1 << 3);
            if (i + 4 < ovp_acc.size() && ovp_acc[i + 4] != 0) vp |= (1 << 4);
            if (i + 5 < ovp_acc.size() && ovp_acc[i + 5] != 0) vp |= (1 << 5);
            if (i + 6 < ovp_acc.size() && ovp_acc[i + 6] != 0) vp |= (1 << 6);
            if (i + 7 < ovp_acc.size() && ovp_acc[i + 7] != 0) vp |= (1 << 7);
            output_valid_pages.push_back(vp);
        }
    }
    // Unconditional drain: the final-write Drain sits inside
    // "if (actual_pages > 0)", so with an empty last buffer mid-loop submits
    // could still be in flight here. Nothing outstanding when we declare durable.
    const auto te0 = std::chrono::steady_clock::now();
    if (int de = page_writer.Drain(); de != 0) {
            if (current_io_retry_context != nullptr) current_io_retry_context->ThrowIfFailed();
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
            log << "[compaction] FATAL: async writer surfaced errno=" << de
                      << std::endl;
        });
        FailIoTerminal(de ? de : EIO, "compaction-writer-drain");
    }
    const auto te1 = std::chrono::steady_clock::now();
    out.t_drain += std::chrono::duration<double>(te1 - te0).count();
    detail::SyncUnreplayableFile(sstable_fd, "sst-fsync");
    const auto te2 = std::chrono::steady_clock::now();
    out.t_fsync += std::chrono::duration<double>(te2 - te1).count();
    flush_seg_hashes();
    // Residual inline-flip batch, then JOIN: the partition's routes are all
    // in (or the merge fails) before it reports success.
    if (!do_flip() || !join_flip() || !join_removal()) {
        { LogCurrentDiagnostic(LogLevel::Error, "compaction", [&](std::ostream& log) { log << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " inline flip failed" << std::endl; }); error = std::error_code(EIO, std::system_category()); }
        FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
    }
    out.t_flip_worker = flip_worker_s;
    const auto te3 = std::chrono::steady_clock::now();
    if (emit_trl_segments) {
        if (!WriteSstableTrlSegment(trl_map, data_directory,
                                    current_sstable_segment_id,
                                    zstd_compression_level, error, current_io_retry_context)) {
            FailIoTerminal(error ? error.value() : EIO, "compaction-merge-partition");
        }
    }
    out.t_trlseg += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - te3).count();
    axiom::storage::close(std::exchange(sstable_fd, -1));
    if (inline_relocation) {
        seal_inline_slice(inline_buffer_end_page);
        const uint64_t final_readable_end =
            sstable_id * 16384ULL + total_pages_written + actual_pages;
        relocate_inline_frontier(UINT64_MAX, final_readable_end,
                                 /*final_frontier=*/true);
        if (!inline_slices.empty() || !inline_hash_buffer.empty() ||
            (streaming_journal && streaming_journal->pending_records() != 0)) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: in-band route journal did not drain"
                          << std::endl;
            });
            std::abort();
        }
    }
    if (spill_source_provenance) {
        // Provenance spills are bounded external-memory scratch, not a
        // recovery journal.  Reopen deletes them after a crash and rebuilds
        // routing exclusively from committed per-SST .trl witnesses.  A
        // durability barrier here therefore cannot make recovery safer; it
        // only forces the complete temporary stream to storage before this
        // process immediately rereads and unlinks it.
        for (size_t b = 0; b < kTransferBuckets; ++b) {
            flush_output_domain(b);
            flush_source_domain(b);
            axiom::storage::close(output_domain_fds[b]);
            axiom::storage::close(source_domain_fds[b]);
            output_domain_fds[b] = -1;
            source_domain_fds[b] = -1;
        }
    }
    // Final partition frontier: publish its complete durable shape, then move
    // every remaining route directly from inputs to the readable output. This
    // is the same ordering as an intermediate seal and leaves no tail debt for
    // the commit coordinator.
    if (on_durable_seal != nullptr && seal_shared != nullptr) {
        BucketMetadata snap;
        std::vector<size_t> source_progress;
        source_progress.reserve(cursors.size());
        for (size_t i = 0; i < cursors.size(); ++i) {
            if (cursors[i].IsMemory()) {
                source_progress.push_back(0);
                continue;
            }
            const size_t local = cursors[i].has_current
                ? cursors[i].reader->GetLastRecordSstIndex()
                : input_runs[i].sst_paths.size();
            source_progress.push_back(input_runs[i].source_sst_begin + local);
        }
        std::lock_guard<std::mutex> lk(seal_shared->mu);
        auto& pp = seal_shared->parts[seal_part];
        pp.chunks = chunk_objects;
        pp.seps = chunk_seps;
        pp.sstable_ids = sstable_ids_created;
        pp.valid_pages = output_valid_pages;
        pp.first_key = out.first_key;
        pp.has_point_deletions = out.has_point_deletions;
        pp.has_multi_versions = out.has_multi_versions;
        pp.has_merge_operands = out.has_merge_operands;
        pp.point_max_seq = out.point_max_seq;
        pp.last_key = out.last_key;
        pp.any = out.keys_consumed != 0;
        snap = BuildSealSnapshot(*seal_shared);
        (*on_durable_seal)(std::move(snap), seal_part, source_progress,
                           /*part_complete=*/true);
    }
    // The final durable-seal callback above publishes this range's output and
    // covered-range redirects before its journal joins a routing cohort. The
    // cohort becomes runnable only after all of its ranges are durable; other
    // merge workers continue producing the next wave in the meantime.
    if (coalesced_bottom_epoch) {
        if (bottom_epoch_producer_staging == nullptr) std::abort();
        const uint64_t staging_write_ns =
            FlushBottomEpochProducerStaging(
                *bottom_epoch_routes, inline_part,
                *bottom_epoch_producer_staging);
        out.t_route_scratch += staging_write_ns / 1e9;
        bottom_epoch_producer_staging_storage =
            BottomEpochRouteProducerStaging{};
        bottom_epoch_producer_staging = nullptr;
        QueueBottomEpochRoutes(*bottom_epoch_routes, out, inline_part);
    }
    if (eager_supersede) {
        if (!join_removal()) std::abort();
        BucketMetadata snap;
        {
            std::lock_guard<std::mutex> lk(seal_shared->mu);
            auto& pp = seal_shared->parts[seal_part];
            pp.chunks = chunk_objects;
            pp.seps = chunk_seps;
            pp.sstable_ids = sstable_ids_created;
            pp.valid_pages = output_valid_pages;
            pp.first_key = out.first_key;
            pp.has_point_deletions = out.has_point_deletions;
            pp.has_multi_versions = out.has_multi_versions;
            pp.has_merge_operands = out.has_merge_operands;
            pp.point_max_seq = out.point_max_seq;
            pp.last_key = last_key;
            pp.any = !chunk_objects.empty();
            snap = BuildSealSnapshot(*seal_shared);
        }
        (*on_seal_publish)(std::move(snap));
        trl_map->SetValueReadSuppressed(flip_output_num, false);

        std::vector<uint64_t> tail_output_hashes;
        for (; pending_rm_next < pending_rm.size(); ++pending_rm_next) {
            auto& pr = pending_rm[pending_rm_next];
            const auto& publish_hashes = resident_input_idx >= 0
                ? pr.output_hashes : pr.hashes;
            tail_output_hashes.insert(tail_output_hashes.end(),
                                      publish_hashes.begin(), publish_hashes.end());
            for (size_t hi = 0; hi < pr.hashes.size(); ++hi) {
                const size_t base = hi * rm_mask_bytes;
                for (size_t bi = 0; bi < rm_mask_bytes; ++bi) {
                    uint8_t mask = base + bi < pr.input_masks.size()
                        ? pr.input_masks[base + bi] : 0;
                    while (mask != 0) {
                        const unsigned bit = static_cast<unsigned>(__builtin_ctz(mask));
                        mask = static_cast<uint8_t>(mask & (mask - 1));
                        const size_t vi = bi * 8 + bit;
                        if (vi < rm_hashes_by_input.size())
                            rm_hashes_by_input[vi].push_back(pr.hashes[hi]);
                    }
                }
            }
        }
        if (!tail_output_hashes.empty()) {
            std::sort(tail_output_hashes.begin(), tail_output_hashes.end());
            trl_map->PutHashBatch(tail_output_hashes.data(), tail_output_hashes.size(),
                                  flip_output_num);
            out.keys_flipped += tail_output_hashes.size();
        }
        std::vector<std::vector<uint64_t>> tail_batches;
        std::vector<uint16_t> tail_values;
        tail_batches.reserve(rm_hashes_by_input.size());
        tail_values.reserve(rm_hashes_by_input.size());
        for (size_t vi = 0; vi < rm_hashes_by_input.size(); ++vi) {
            if (rm_hashes_by_input[vi].empty() ||
                flip_input_numbers[vi] == flip_output_num) continue;
            tail_batches.push_back(std::move(rm_hashes_by_input[vi]));
            tail_values.push_back(flip_input_numbers[vi]);
        }
        trl_map->RemoveRoutesByHashBatchesIncremental(tail_batches, tail_values);
        pending_rm.clear();
        pending_rm_next = 0;
    }

    out.valid_pages = std::move(output_valid_pages);
    out.chunk_objects = std::move(chunk_objects);
    out.chunk_seps = std::move(chunk_seps);
    out.sstable_ids = std::move(sstable_ids_created);
    for (const RunCursor& c : cursors)
        if (c.reader) out.t_refill += c.reader->RefillSeconds();
    {
        const auto t_done = std::chrono::steady_clock::now();
        const double loop_s = std::chrono::duration<double>(t_done - t_open).count();
        const double waits = out.t_flip + out.t_acquire + out.t_drain +
                             out.t_fsync + out.t_trlseg + out.t_refill +
                             out.t_route_scratch;
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] partition " << output_bucket_id << " base=" << first_sstable_id
                 << ": open=" << std::fixed << std::setprecision(2)
                 << std::chrono::duration<double>(t_open - t_enter).count()
                 << "s loop=" << loop_s
                 << "s keys=" << keys_emitted << " tombstones-dropped=" << out.tombstones_dropped
                 << " range-keys-dropped=" << out.range_keys_dropped
                 << " ssts=" << out.sstable_ids.size()
                 << " | waits flip=" << out.t_flip
                 << " (flipw=" << out.t_flip_worker << ")"
                 << " acq=" << out.t_acquire
                 << " drain=" << out.t_drain
                 << " fsync=" << out.t_fsync
                 << " trlseg=" << out.t_trlseg
                 << " refill=" << out.t_refill
                 << " routeio=" << out.t_route_scratch
                 << " sum=" << waits << " (" << std::setprecision(0)
                 << (loop_s > 0 ? 100.0 * waits / loop_s : 0.0)
                 << "% of loop)" << std::setprecision(2) << '\n';
        });
    }
    return true;
}

}  // namespace

uint64_t RouteDestinationDebtUpperBound(
    uint64_t output_records, uint32_t bits_per_entry,
    uint64_t destination_chunks) {
    if (output_records == 0) return 0;
    if (bits_per_entry == 0 || destination_chunks == 0)
        return UINT64_MAX;
    if (output_records > (UINT64_MAX - 7u) / bits_per_entry)
        return UINT64_MAX;
    const uint64_t packed_bits = output_records * bits_per_entry;
    const uint64_t packed_bytes = packed_bits / 8u +
        static_cast<uint64_t>((packed_bits & 7u) != 0);

    // HeapAllocationSize rounds the entry count to four and the resulting byte
    // count to sixteen. Across Rinne's complete pooled-class table and its
    // page-rounded large path, allocator-visible block bytes are at most
    // 17/16 of that requested total. Each transient successor also owns one
    // handle-table slot whose current width is reported by the active TRL
    // entries allocator (zero for the direct-malloc A/B mode). This is
    // allocator-visible accounting without charging a fictitious whole page
    // to every small packed chunk or duplicating allocator layout constants.
    const uint64_t per_chunk_rounding =
        (static_cast<uint64_t>(bits_per_entry) * 3u + 7u) / 8u +
        16u;
    const uint64_t touched_chunks = std::min(
        output_records, destination_chunks);
    if (per_chunk_rounding != 0 &&
        touched_chunks > (UINT64_MAX - packed_bytes) /
            per_chunk_rounding) {
        return UINT64_MAX;
    }
    const uint64_t requested =
        packed_bytes + touched_chunks * per_chunk_rounding;
    if (requested > (UINT64_MAX - 15u) / 17u)
        return UINT64_MAX;
    const uint64_t allocator_blocks =
        (requested * 17u + 15u) / 16u;
    const uint64_t handle_entry_bytes = TrlEntriesHandleSlotBytes();
    if (handle_entry_bytes != 0 && touched_chunks >
        (UINT64_MAX - allocator_blocks) / handle_entry_bytes) {
        return UINT64_MAX;
    }
    return allocator_blocks +
        touched_chunks * handle_entry_bytes;
}

ExternalRouteInnerPlan PlanExternalRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    bool preserve_whole_domain_concurrency) {
    ExternalRouteInnerPlan plan;
    // External epochs preserve natural whole-domain concurrency where two
    // complete workspaces still fit. Streaming callers instead provide an
    // explicit worker share per admitted buffer. Both charge the same fixed
    // child scratch and simultaneous chunk-replacement overlap to the gate.
    if (whole_workspace_bytes == 0 || whole_workspace_bytes > available_bytes ||
        (preserve_whole_domain_concurrency &&
         available_bytes / whole_workspace_bytes >= 2) || block_records == 0 ||
        domain_bits >= mutation_chunk_prefix_bits || mutation_chunk_prefix_bits > 63 ||
        mask_bytes > (UINT64_MAX - detail::kPublishedRadixFixedScratchBytes) / 192u)
        return plan;
    const uint64_t fixed_per_child = detail::kPublishedRadixFixedScratchBytes +
        static_cast<uint64_t>(mask_bytes) * 192u;
    const unsigned extra_bits = std::min(8u, mutation_chunk_prefix_bits - domain_bits);
    const size_t maximum_lanes = std::min({route_workers,
        size_t{1} << extra_bits, count / block_records});
    const uint64_t spare = available_bytes - whole_workspace_bytes;
    for (size_t lanes = 2; lanes <= maximum_lanes; lanes *= 2) {
        if (fixed_per_child > UINT64_MAX / (lanes - 1) ||
            map_transient_bytes > UINT64_MAX / (lanes - 1)) break;
        const uint64_t task_metadata = (lanes + 1u) * kRouteScratchDirectAlignment;
        const uint64_t fixed_scratch = (lanes - 1u) * fixed_per_child;
        if (fixed_scratch > UINT64_MAX - task_metadata) break;
        const uint64_t scratch = fixed_scratch + task_metadata;
        const uint64_t map = (lanes - 1u) * map_transient_bytes;
        if (scratch > spare || map > spare - scratch) break;
        plan = ExternalRouteInnerPlan{lanes, scratch, map};
    }
    return plan;
}

ExternalRouteInnerPlan PlanStreamingRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    size_t* ordinary_lanes) {
    const size_t ordinary_share = std::max<size_t>(1, route_workers / 4u);
    const auto ordinary = PlanExternalRouteInnerParallel(
        whole_workspace_bytes, available_bytes, map_transient_bytes, count,
        mask_bytes, block_records, domain_bits, mutation_chunk_prefix_bits,
        ordinary_share, false);
    if (ordinary_lanes != nullptr) *ordinary_lanes = ordinary.lanes;
    if (whole_workspace_bytes == 0 || whole_workspace_bytes > available_bytes ||
        route_workers == 0)
        return ordinary;

    // Existing child partitioning supports at most eight extra prefix bits.
    // Bound before rounding, including SIZE_MAX worker-count inputs.
    size_t expanded_share = 1;
    while (expanded_share < ordinary_share && expanded_share < 256u)
        expanded_share *= 2u;
    expanded_share = std::min(expanded_share, route_workers);
    if (expanded_share <= ordinary.lanes) return ordinary;

    // The ordinary helper proves these additions fit. Keep subtraction-first
    // checks here so degenerate inputs cannot turn overflow into a cheap slot.
    const uint64_t spare = available_bytes - whole_workspace_bytes;
    if (ordinary.scratch_extra_bytes > spare ||
        ordinary.map_extra_bytes > spare - ordinary.scratch_extra_bytes)
        return ordinary;
    const uint64_t ordinary_total = whole_workspace_bytes +
        ordinary.scratch_extra_bytes + ordinary.map_extra_bytes;
    const uint64_t slots = available_bytes / ordinary_total;
    // Deliberately no four-slot cap: small tail batches can already admit six
    // or many more buffers. Charging <= available/slots preserves room for
    // (slots-1) equal-sized ordinary peers; repeated admissions preserve all
    // slots by induction. Heterogeneous peers retain their exact normal gate.
    const uint64_t slot_bytes = available_bytes / slots;
    const auto expanded = PlanExternalRouteInnerParallel(
        whole_workspace_bytes, slot_bytes, map_transient_bytes, count,
        mask_bytes, block_records, domain_bits, mutation_chunk_prefix_bits,
        expanded_share, false);
    return expanded.lanes >= ordinary.lanes ? expanded : ordinary;
}

ExternalRouteInnerPlan PlanElasticStreamingRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    size_t active_batches, size_t ready_batches, size_t* ordinary_lanes) {
    const auto baseline = PlanStreamingRouteInnerParallel(
        whole_workspace_bytes, available_bytes, map_transient_bytes, count,
        mask_bytes, block_records, domain_bits, mutation_chunk_prefix_bits,
        route_workers, ordinary_lanes);
    if (baseline.lanes != 8 || route_workers < 16 || ready_batches == 0 ||
        whole_workspace_bytes == 0 || whole_workspace_bytes > available_bytes)
        return baseline;

    const uint64_t spare = available_bytes - whole_workspace_bytes;
    if (baseline.scratch_extra_bytes > spare ||
        baseline.map_extra_bytes > spare - baseline.scratch_extra_bytes)
        return baseline;
    const uint64_t baseline_total = whole_workspace_bytes +
        baseline.scratch_extra_bytes + baseline.map_extra_bytes;
    const uint64_t slots = available_bytes / baseline_total;
    // Include memory admission in the occupancy estimate: a long ready queue
    // cannot fill 24 workers if only one or two eight-lane buffers fit. Active
    // work from this transfer is included, but this is not an assertion that
    // the shared database-wide pool has no other jobs. Its normal cooperative
    // scheduler continues to share the same physical workers across them.
    const size_t underfilled_batches = (route_workers - 1u) / baseline.lanes;
    if (active_batches >= underfilled_batches ||
        std::min<uint64_t>(ready_batches, slots) >
            underfilled_batches - active_batches)
        return baseline;

    const auto expanded = PlanExternalRouteInnerParallel(
        whole_workspace_bytes, available_bytes / slots, map_transient_bytes,
        count, mask_bytes, block_records, domain_bits, mutation_chunk_prefix_bits,
        16, false);
    return expanded.lanes >= baseline.lanes ? expanded : baseline;
}

ExternalRouteEpochPlan PlanExternalRouteEpoch(
    size_t per_job_partitions,
    size_t aggregate_range_workers, uint64_t input_bytes) {
    ExternalRouteEpochPlan plan;
    plan.desired_partitions = std::max<size_t>(
        1, std::max(per_job_partitions, aggregate_range_workers));
    // A range is a non-preemptive executor task. Eight whole-fold ranges let
    // a large job monopolize every worker for30s before a newly queued upper
    // fold could begin. Queue finer lexicographic ranges without adding live
    // readers/writers: four64MiB SSTs are one structural work quantum (~1–4M
    // ordinary records), capped128 to bound ordinal metadata/frontier width.
    constexpr uint64_t kRangeInputBytes = 4u * (64u << 20);
    constexpr size_t kMaximumQueuedRanges = 128;
    const uint64_t work_ranges = input_bytes / kRangeInputBytes +
        static_cast<uint64_t>(input_bytes % kRangeInputBytes != 0);
    plan.desired_partitions = std::max(plan.desired_partitions,
        static_cast<size_t>(std::min<uint64_t>(kMaximumQueuedRanges, work_ranges)));
    plan.active_partitions = std::min(plan.desired_partitions,
        std::max<size_t>(1, aggregate_range_workers));
    return plan;
}

uint64_t StreamingRouteFixedBytes(size_t producers, size_t active_producers,
                                 size_t domains, uint64_t extra_per_producer) {
    if (producers == 0 || active_producers == 0 || active_producers > producers ||
        domains == 0) return UINT64_MAX;
    using Wide = unsigned __int128;
    const Wide bytes = (Wide{domains} + producers + 1u) * 4096u +
        Wide{active_producers} * detail::StreamingRouteProducerBuffer::kResidentBytes +
        Wide{domains} * detail::StreamingRouteJournal::kResidentBytes +
        Wide{producers} * extra_per_producer;
    return bytes > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(bytes);
}

StreamingRouteDomainPlan PlanStreamingRouteDomains(
    uint64_t memory_limit_bytes, size_t producers, size_t active_producers,
    uint64_t extra_per_producer, size_t mask_bytes, bool stable_reuse_possible,
    uint32_t destination_bits_per_entry, uint64_t destination_chunks,
    unsigned maximum_domain_bits, unsigned mutation_chunk_prefix_bits,
    size_t route_workers, bool inner_parallel) {
    using Journal = detail::StreamingRouteJournal;
    using Wide = unsigned __int128;
    const StreamingRouteDomainPlan empty;
    if (producers == 0 || active_producers == 0 || active_producers > producers ||
        memory_limit_bytes == 0 || mask_bytes == 0 ||
        mask_bytes > Journal::kBlockBytes - sizeof(Journal::Header) - 8u ||
        producers > (Journal::kBlockBytes - sizeof(Journal::Header) -
                     8u - mask_bytes) / sizeof(uint64_t) ||
        destination_bits_per_entry == 0 || destination_chunks == 0 ||
        route_workers == 0 || maximum_domain_bits > 8u ||
        maximum_domain_bits > mutation_chunk_prefix_bits ||
        mutation_chunk_prefix_bits > 63u ||
        destination_chunks % (uint64_t{1} << maximum_domain_bits) != 0)
        return empty;
    const uint64_t stride = 8u + static_cast<uint64_t>(mask_bytes);
    const size_t block_records = (Journal::kBlockBytes - sizeof(Journal::Header) -
        producers * sizeof(uint64_t)) / stride;
    if (block_records == 0) return empty;

    bool exact_fallback = false;
    auto candidate = [&](unsigned bits, uint64_t maximum_records = UINT64_MAX) {
        StreamingRouteDomainPlan plan;
        plan.domain_bits = bits;
        plan.domain_count = size_t{1} << bits;
        plan.fixed_bytes = StreamingRouteFixedBytes(
            producers, active_producers, plan.domain_count, extra_per_producer);
        if (plan.fixed_bytes >= memory_limit_bytes) return empty;
        const uint64_t available = memory_limit_bytes - plan.fixed_bytes;
        // Preserve the established four-buffer sizing rule. The change is
        // which prefix owns each buffer, not extra record storage or workers.
        const uint64_t records = std::min(maximum_records,
            available / (4u * (stride +
                (static_cast<uint64_t>(destination_bits_per_entry) + 7u) / 8u)));
        uint64_t aligned_records = records / block_records * block_records;
        if (aligned_records == 0 || aligned_records > SIZE_MAX) return empty;
        const auto charge = [&](uint64_t count) -> Wide {
            const Wide raw = (Wide{count} * stride + 4095u) & ~Wide{4095u};
            return raw + TRLMap::PublishedRelocationScratchUpperBound(
                static_cast<size_t>(count), mask_bytes, stable_reuse_possible, true) +
                RouteDestinationDebtUpperBound(count, destination_bits_per_entry,
                                               destination_chunks >> bits);
        };
        if (exact_fallback) {
            // A sparse, widened destination can touch one allocator block and
            // handle per output. The packed-BPE estimate above does not charge
            // that overhead. If every nominal plan fails, size the same four
            // buffers from the full monotone charge instead. Search only whole
            // journal blocks, before any producer or mutation is admitted.
            // Keeping the four-buffer share leaves room for map overlap when
            // dispatch admits fewer buffers; dispatch still charges that bound.
            uint64_t lo = 0, hi = aligned_records / block_records;
            while (lo < hi) {
                const uint64_t mid = lo + (hi - lo + 1u) / 2u;
                if (charge(mid * block_records) <= available / 4u) lo = mid;
                else hi = mid - 1u;
            }
            aligned_records = lo * block_records;
            if (aligned_records == 0) return empty;
        }
        plan.records_per_buffer = static_cast<size_t>(aligned_records);
        const Wide whole = charge(aligned_records);
        if (whole > available) return empty;
        plan.known_mutation_bytes = static_cast<uint64_t>(whole);
        if (inner_parallel) {
            const auto inner = PlanExternalRouteInnerParallel(
                plan.known_mutation_bytes, available, 0, plan.records_per_buffer,
                mask_bytes, block_records, bits, mutation_chunk_prefix_bits,
                std::max<size_t>(1, route_workers / 4u), false);
            plan.inner_lanes = inner.lanes;
            plan.known_mutation_bytes += inner.scratch_extra_bytes;
        }
        plan.projected_buffers = static_cast<size_t>(std::min<uint64_t>(
            std::min<size_t>(4, plan.domain_count),
            available / plan.known_mutation_bytes));
        if (plan.projected_buffers == 0) return empty;
        plan.map_headroom_bytes = available -
            plan.projected_buffers * plan.known_mutation_bytes;
        return plan;
    };

    // The previous one-third rule is only a reference for preserving viable
    // concurrency/headroom, not a ceiling on domains. Charging queued ordinal
    // controls used to push a 31-producer epoch from16 to8 domains despite
    // ample space for16. That doubled the resident chunks visited per batch.
    unsigned reference_bits = maximum_domain_bits;
    while (reference_bits != 0 && StreamingRouteFixedBytes(
            producers, active_producers, size_t{1} << reference_bits,
            extra_per_producer) > memory_limit_bytes / 3u)
        --reference_bits;
    const auto reference = candidate(reference_bits);
    StreamingRouteDomainPlan best = reference;
    Wide best_coverage = Wide{best.domain_count} * best.records_per_buffer;
    for (unsigned bits = reference.domain_count == 0 ? 0u : reference_bits;
         bits <= maximum_domain_bits; ++bits) {
        auto plan = candidate(bits);
        if (plan.domain_count == 0) continue;
        if (reference.domain_count != 0) {
            const uint64_t available = memory_limit_bytes - plan.fixed_bytes;
            if (available <= reference.map_headroom_bytes) continue;
            const uint64_t batch_limit = (available - reference.map_headroom_bytes) /
                reference.projected_buffers;
            // Added journals must not consume the old common-width overlap
            // headroom. Trim only whole blocks if necessary. Raw bytes alone
            // give a safe decrease (allowing worst-case page-rounding loss);
            // scratch/debt cannot grow when records shrink. Inner parallelism
            // can grow at most8 times, so at most9 fixed arithmetic corrections
            // suffice; an unfundable candidate is simply discarded.
            for (unsigned adjustment = 0;
                 plan.domain_count != 0 && plan.known_mutation_bytes > batch_limit &&
                     adjustment <= 8u;
                 ++adjustment) {
                const Wide deficit = plan.known_mutation_bytes - batch_limit;
                const Wide trim_records = (deficit + 4095u + stride - 1u) / stride;
                const Wide trim_blocks = (trim_records + block_records - 1u) /
                    block_records;
                const Wide trim = trim_blocks * block_records;
                if (trim >= plan.records_per_buffer) {
                    plan = empty;
                    break;
                }
                plan = candidate(bits,
                    plan.records_per_buffer - static_cast<uint64_t>(trim));
            }
            if (plan.domain_count == 0 || plan.known_mutation_bytes > batch_limit ||
                plan.projected_buffers < reference.projected_buffers ||
                plan.inner_lanes != reference.inner_lanes) continue;
            // At the SAME reference batch width, the candidate leaves at
            // least as much space for map replacement/lazy-widen overlap.
            // Equal inner width preserves the number of simultaneous map
            // replacements; finer domains have no larger map-bound maximum. Dispatch
            // still measures/charges the actual bound; projected extra buffers
            // are not a promise of real concurrency under arbitrary overlap.
        }
        const Wide coverage = Wide{plan.domain_count} * plan.records_per_buffer;
        if (best.domain_count == 0 || coverage > best_coverage) {
            best = plan;
            best_coverage = coverage;
        }
    }
    if (best.domain_count != 0) return best;

    // Keep every already-funded plan unchanged. Failure of a nominal batch
    // size is not evidence that the configured gate cannot fund a mutation.
    exact_fallback = true;
    for (unsigned bits = 0; bits <= maximum_domain_bits; ++bits) {
        const auto plan = candidate(bits);
        const Wide coverage = Wide{plan.domain_count} * plan.records_per_buffer;
        if (plan.domain_count != 0 && coverage > best_coverage) {
            best = plan;
            best_coverage = coverage;
        }
    }
    return best;
}

ExternalRouteDomainPlan PlanExternalRouteDomains(
    uint64_t route_records_upper_bound,
    uint64_t memory_limit_bytes,
    size_t mask_bytes,
    bool stable_reuse_possible,
    uint32_t destination_bits_per_entry,
    uint64_t destination_chunks,
    unsigned mutation_chunk_prefix_bits,
    unsigned source_chunk_prefix_bits,
    size_t route_workers,
    size_t producer_partitions) {
    if (route_records_upper_bound == 0 || memory_limit_bytes == 0 ||
        mask_bytes == 0 || destination_bits_per_entry == 0 ||
        destination_chunks == 0 || route_workers == 0 ||
        producer_partitions == 0) {
        throw std::invalid_argument("invalid external route-domain inputs");
    }
    const unsigned maximum_bits = std::min<unsigned>(
        mutation_chunk_prefix_bits,
        static_cast<unsigned>(std::min<size_t>(63, sizeof(size_t) * 8 - 1)));
    if (mask_bytes > UINT16_MAX - sizeof(uint64_t)) {
        throw std::length_error("route scratch record is not representable");
    }
    ExternalRouteDomainPlan best;
    best.projected_lanes = 0;
    bool found = false;
    bool best_meets_io_floor = false;
    for (unsigned bits = 0; bits <= maximum_bits; ++bits) {
        const size_t domains = size_t{1} << bits;
        if (destination_chunks % domains != 0) continue;
        const unsigned retirement_bits = std::min(
            bits, source_chunk_prefix_bits);
        const size_t retirement_domains = size_t{1} << retirement_bits;

        const uint64_t staging_per_partition =
            BottomEpochProducerStagingBytes(domains, mask_bytes);
        if (staging_per_partition == UINT64_MAX ||
            staging_per_partition > UINT64_MAX / producer_partitions) {
            continue;
        }
        const uint64_t staging_reserved =
            staging_per_partition * producer_partitions;
        uint64_t scheduler_metadata_bytes = 0;
        auto add_metadata = [&](uint64_t bytes) {
            if (bytes > UINT64_MAX - scheduler_metadata_bytes)
                return false;
            scheduler_metadata_bytes += bytes;
            return true;
        };
        try {
            if (!add_metadata(RouteObjectArray<
                    BottomEpochRouteTransfer::Domain>::MappingBytes(domains)) ||
                !add_metadata(RouteObjectArray<
                    BottomEpochRouteDomainWriter>::MappingBytes(domains)) ||
                !add_metadata(RouteObjectArray<
                    BottomEpochRouteTransfer::RetirementDomain>::MappingBytes(
                        retirement_domains))) {
                continue;
            }
        } catch (const std::length_error&) {
            continue;
        }
        auto allocator_block_bound = [&](uint64_t payload) {
            constexpr uint64_t kMallocHeaderBound = 2u * sizeof(size_t);
            if (payload > UINT64_MAX - kMallocHeaderBound -
                    (kRouteScratchDirectAlignment - 1u)) {
                return UINT64_MAX;
            }
            const uint64_t with_header = payload + kMallocHeaderBound;
            return (with_header + kRouteScratchDirectAlignment - 1u) /
                kRouteScratchDirectAlignment *
                kRouteScratchDirectAlignment;
        };
        // Remaining epoch owners use ordinary allocator blocks. Charge each
        // independently so page/size-class slack cannot disappear inside one
        // aggregate rounding: producer map, cohort, scratch owner/path, input
        // value vectors, and three staging arrays per producer.
        const uint64_t input_slots = static_cast<uint64_t>(mask_bytes) * 8u;
        if (producer_partitions > UINT64_MAX / sizeof(size_t)) continue;
        const std::array<uint64_t, 6> fixed_payloads{
            static_cast<uint64_t>(producer_partitions) * sizeof(size_t),
            sizeof(BottomEpochRouteCohort),
            sizeof(BottomEpochRouteScratchFile),
            kRouteScratchDirectAlignment,
            input_slots * sizeof(uint16_t),
            input_slots * sizeof(uint16_t)};
        bool metadata_valid = true;
        for (uint64_t payload : fixed_payloads) {
            const uint64_t bounded = allocator_block_bound(payload);
            if (bounded == UINT64_MAX || !add_metadata(bounded)) {
                metadata_valid = false;
                break;
            }
        }
        if (!metadata_valid || producer_partitions >
                UINT64_MAX / (3u * kRouteScratchDirectAlignment) ||
            !add_metadata(static_cast<uint64_t>(producer_partitions) *
                3u * kRouteScratchDirectAlignment) ||
            route_workers > UINT64_MAX / kRouteScratchDirectAlignment ||
            // One allocator page per live write task conservatively covers
            // std::function spill storage and deque/control growth. The task
            // permit is exactly the runtime route-worker count below.
            !add_metadata(static_cast<uint64_t>(route_workers) *
                kRouteScratchDirectAlignment)) {
            continue;
        }
        if (staging_reserved > UINT64_MAX - scheduler_metadata_bytes ||
            staging_reserved + scheduler_metadata_bytes >=
                memory_limit_bytes) {
            continue;
        }
        const uint64_t writer_and_index_budget =
            memory_limit_bytes - staging_reserved -
            scheduler_metadata_bytes;

        const uint64_t maximum_format_block_bytes =
            static_cast<uint64_t>(UINT32_MAX) -
            (static_cast<uint64_t>(UINT32_MAX) %
             kRouteScratchDirectAlignment);
        uint64_t maximum_block_bytes = std::min(
            writer_and_index_budget / domains,
            maximum_format_block_bytes);
        maximum_block_bytes -=
            maximum_block_bytes % kRouteScratchDirectAlignment;
        const uint64_t records_per_domain =
            route_records_upper_bound / domains +
            static_cast<uint64_t>(
                route_records_upper_bound % domains != 0);
        const uint64_t debt = RouteDestinationDebtUpperBound(
            records_per_domain, destination_bits_per_entry,
            destination_chunks / domains);
        if (debt == UINT64_MAX ||
            maximum_block_bytes < kRouteScratchDirectAlignment) {
            continue;
        }

        uint64_t target_aggregate_writer_bytes = UINT64_MAX;
        if (route_workers <= UINT64_MAX /
                kRouteScratchRequestsPerWorker /
                kRouteScratchEfficientRequestBytes) {
            target_aggregate_writer_bytes =
                static_cast<uint64_t>(route_workers) *
                kRouteScratchRequestsPerWorker *
                kRouteScratchEfficientRequestBytes;
        }
        uint64_t target_block_bytes =
            target_aggregate_writer_bytes == UINT64_MAX
            ? UINT64_MAX
            : target_aggregate_writer_bytes / domains +
                static_cast<uint64_t>(
                    target_aggregate_writer_bytes % domains != 0);
        if (target_block_bytes < kRouteScratchDirectAlignment) {
            target_block_bytes = kRouteScratchDirectAlignment;
        } else if (target_block_bytes != UINT64_MAX) {
            const uint64_t remainder =
                target_block_bytes % kRouteScratchDirectAlignment;
            if (remainder != 0) {
                const uint64_t padding =
                    kRouteScratchDirectAlignment - remainder;
                target_block_bytes = target_block_bytes >
                        UINT64_MAX - padding
                    ? UINT64_MAX
                    : target_block_bytes + padding;
            }
        }

        struct CandidateLayout {
            size_t block_records = 0;
            size_t block_bytes = 0;
            uint64_t extent_index_bytes = 0;
            size_t extent_capacity = 0;
            size_t projected_lanes = 0;
            uint64_t producer_bytes = UINT64_MAX;
        } layout;

        auto consider_block = [&](uint64_t candidate_bytes) {
            if (candidate_bytes < kRouteScratchDirectAlignment ||
                candidate_bytes > maximum_block_bytes ||
                candidate_bytes > SIZE_MAX ||
                candidate_bytes % kRouteScratchDirectAlignment != 0) {
                return;
            }
            size_t capacity = RouteScratchRecordCapacity(
                static_cast<size_t>(candidate_bytes), mask_bytes);
            capacity = std::min<size_t>(capacity, UINT32_MAX);
            if (capacity == 0) return;

            const uint64_t full_blocks =
                route_records_upper_bound / capacity;
            const uint64_t tail_bound = std::min<uint64_t>(
                domains, route_records_upper_bound);
            if (full_blocks > UINT64_MAX - tail_bound) return;
            const uint64_t extent_bound = full_blocks + tail_bound;
            // UINT32_MAX is the chain terminator, so the largest valid index
            // is UINT32_MAX-1 and at most UINT32_MAX extents are addressable.
            if (extent_bound == 0 || extent_bound > UINT32_MAX ||
                extent_bound > (UINT64_MAX -
                    (kRouteScratchDirectAlignment - 1u)) /
                    sizeof(BottomEpochRouteExtent)) {
                return;
            }
            const uint64_t raw_index_bytes =
                extent_bound * sizeof(BottomEpochRouteExtent);
            const uint64_t index_bytes =
                (raw_index_bytes + kRouteScratchDirectAlignment - 1u) /
                kRouteScratchDirectAlignment *
                kRouteScratchDirectAlignment;
            if (domains > UINT64_MAX / candidate_bytes) return;
            const uint64_t writer_bytes =
                static_cast<uint64_t>(domains) * candidate_bytes;
            if (index_bytes > writer_and_index_budget ||
                writer_bytes > writer_and_index_budget - index_bytes) {
                return;
            }

            const uint64_t consumer = BottomEpochMemoryBytes(
                static_cast<size_t>(std::min<uint64_t>(
                    records_per_domain, static_cast<uint64_t>(SIZE_MAX))),
                mask_bytes, stable_reuse_possible,
                static_cast<size_t>(candidate_bytes), 0);
            if (consumer == UINT64_MAX ||
                consumer > UINT64_MAX - debt ||
                index_bytes > memory_limit_bytes -
                    scheduler_metadata_bytes) {
                return;
            }
            const uint64_t lane_bytes = consumer + debt;
            const uint64_t consumer_gate =
                memory_limit_bytes - index_bytes -
                scheduler_metadata_bytes;
            const size_t memory_lanes = lane_bytes == 0
                ? route_workers
                : static_cast<size_t>(consumer_gate / lane_bytes);
            const size_t lanes = std::min(
                route_workers, std::min(domains, memory_lanes));
            const uint64_t producer_bytes = writer_bytes + index_bytes;
            bool better = lanes > layout.projected_lanes;
            if (lanes == layout.projected_lanes &&
                layout.block_records != 0) {
                const bool candidate_meets_io_target =
                    candidate_bytes >= target_block_bytes;
                const bool layout_meets_io_target =
                    layout.block_bytes >= target_block_bytes;
                if (candidate_meets_io_target != layout_meets_io_target) {
                    better = candidate_meets_io_target;
                } else if (candidate_meets_io_target) {
                    // Both are large enough: retain the smaller resident
                    // partial-block matrix.
                    better = candidate_bytes < layout.block_bytes;
                } else {
                    // The gate cannot reach the target: retain the largest
                    // request it can support.
                    better = candidate_bytes > layout.block_bytes;
                }
                if (candidate_bytes == layout.block_bytes) {
                    better = producer_bytes < layout.producer_bytes;
                }
            } else if (lanes == layout.projected_lanes) {
                better = true;
            }
            if (better) {
                layout.block_records = capacity;
                layout.block_bytes = static_cast<size_t>(candidate_bytes);
                layout.extent_index_bytes = index_bytes;
                layout.extent_capacity =
                    static_cast<size_t>(extent_bound);
                layout.projected_lanes = lanes;
                layout.producer_bytes = producer_bytes;
            }
        };

        // Search a logarithmic set of page-aligned layouts. Powers of two and
        // their 3/2 midpoints bracket the convex writer-bytes versus
        // extent-index tradeoff without making a database-size threshold or a
        // fixed domain/block target part of the policy. The largest admissible
        // request is included explicitly for tight small-fold gates.
        for (uint64_t pages = 1;;) {
            if (pages > maximum_block_bytes /
                    kRouteScratchDirectAlignment) {
                break;
            }
            consider_block(pages * kRouteScratchDirectAlignment);
            if (pages <= UINT64_MAX / 3u) {
                const uint64_t midpoint_pages = pages * 3u / 2u;
                if (midpoint_pages > pages &&
                    midpoint_pages <= maximum_block_bytes /
                        kRouteScratchDirectAlignment) {
                    consider_block(
                        midpoint_pages * kRouteScratchDirectAlignment);
                }
            }
            if (pages > UINT64_MAX / 2u) break;
            pages *= 2u;
        }
        consider_block(target_block_bytes);
        consider_block(maximum_block_bytes);
        if (layout.block_records == 0 || layout.extent_capacity == 0 ||
            layout.projected_lanes == 0) {
            continue;
        }

        const size_t projected_lanes = layout.projected_lanes;
        const bool meets_io_floor =
            layout.block_bytes >= kRouteScratchMinimumRequestBytes;
        const bool better_domain_plan =
            !found ||
            (meets_io_floor != best_meets_io_floor
                 ? meets_io_floor
                 : projected_lanes > best.projected_lanes);
        if (better_domain_plan) {
            found = true;
            best_meets_io_floor = meets_io_floor;
            best.domain_bits = bits;
            best.domain_count = domains;
            best.retirement_domain_bits = retirement_bits;
            best.retirement_domain_count = retirement_domains;
            best.projected_lanes = projected_lanes;
            best.producer_block_records = layout.block_records;
            best.direct_block_bytes = layout.block_bytes;
            best.producer_staging_bytes_per_partition =
                staging_per_partition;
            best.producer_staging_reserved_bytes = staging_reserved;
            best.scheduler_metadata_bytes = scheduler_metadata_bytes;
            best.extent_index_bytes = layout.extent_index_bytes;
            best.extent_capacity = layout.extent_capacity;
        }
        // The first full-width plan is the least fragmented plan which can
        // occupy every executor lane. If it falls below the I/O floor, every
        // finer prefix has no more bytes per writer; a coarser qualifying plan
        // already examined above remains authoritative.
        if (projected_lanes == route_workers) break;
    }
    if (!found || best.projected_lanes == 0) {
        throw std::length_error(
            "route transient budget cannot form an admissible domain");
    }
    return best;
}

std::optional<BucketMetadata> CompactRuns(
    const std::string& data_directory,
    const std::vector<std::string>& input_bucket_ids,
    BucketIdAllocator* bucket_id_allocator,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    bool align_small_records,
    TRLMap* trl_map,
    std::error_code& error,
    int output_tier,
    uint32_t output_tier_window,
    const std::function<void(const BucketMetadata&)>& on_output_registered,
    int consumed_level_idx,
    int consumed_level_idx2,
    const std::function<bool(const std::string&)>& on_output_allocated,
    int merge_partitions,
    const std::function<void(BucketMetadata)>& on_seal_publish,
    std::optional<uint16_t> output_route_value,
    std::optional<uint16_t> resident_input_value,
    const std::function<void(const std::vector<std::string>&)>&
        on_inputs_quiesce,
    const std::function<void()>& on_route_retirement_begin,
    uint32_t bottom_regeneration_keff,
    const std::function<bool()>& should_cancel,
    const std::function<void(const BucketMetadata&)>& on_output_rollback,
    const std::function<void(CompactionFragmentCommit&&)>&
        on_fragment_commit,
    const std::vector<CompactionMemtableInput>* memory_inputs,
    FlushSortExecutor* sort_executor,
    CompactionExecutor* compaction_executor,
    const std::function<std::shared_ptr<const BucketMetadata>(
        const std::string&)>& input_metadata_lookup,
    MemtableBudgetController* shared_memory_budget,
    const CompactionSourceFusion* source_fusion,
    const CompactionDestinationFold* destination_fold, OptionalCompactionIo* optional_io,
    bool same_tier_coalescence,
    const std::function<bool(size_t, size_t, size_t)>* range_dispatch_gate,
    bool io_gate_required_work, uint64_t tombstone_gc_before,
    FileNumberAllocator* file_numbers, const VersionRetention* retention,
    const MergeOperatorRegistry* merge_operators,
    const CompactionFilterRegistry* compaction_filters, bool rewrite_cohort,
    const std::function<void(MemtableBudgetController::WorkspaceReservation&&)>&
        retain_terminal_workspace) {
    DiagnosticScope diagnostics(trl_map ? trl_map->Diagnostics() : current_diagnostic_context);
    const auto t_f0 = std::chrono::steady_clock::now();
    error.clear();
    if (input_bucket_ids.empty() &&
        (memory_inputs == nullptr || memory_inputs->empty())) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!bucket_id_allocator) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!ValidateFlushParams(pages_before_flush, error))
        return std::nullopt;
    const uint64_t output_file_number = file_numbers ? file_numbers->Allocate(error) : 0;
    if (error) {
        // No output bucket or producer has been admitted. The DB caller's
        // claim guard releases its sources, while the sticky identity error
        // requires reopen rather than another candidate/whole-job retry.
        if (current_io_retry_context)
            FailIoDurability(error.value(), "compaction-file-number-reservation");
        return std::nullopt;
    }

    // Legacy/direct callers also need one shared cancellation owner before
    // any worker borrows their buffers. A checked terminal failure must wake
    // sibling retained-I/O retries before the invocation can join them. Keep
    // native callers' exact context and job; the fallback has no DB callback.
    std::optional<IoRetryContext> standalone_retry_context;
    if (current_io_retry_context == nullptr) {
        standalone_retry_context.emplace();
        standalone_retry_context->SetDiagnostics(current_diagnostic_context);
        standalone_retry_context->SetMaxTransferBytes(storage::MaxTransferBytesForPath(data_directory));
    }
    IoRetryScope invocation_retry_scope(standalone_retry_context
        ? &*standalone_retry_context : current_io_retry_context);

    CompactionDestinationFold rewrite_binding;
    if (rewrite_cohort) {
        bool valid = trl_map && output_tier > 0 && consumed_level_idx < 0 &&
            consumed_level_idx2 < 0 && !source_fusion && !destination_fold &&
            !same_tier_coalescence && !output_route_value && !resident_input_value &&
            (!memory_inputs || memory_inputs->empty()) && on_seal_publish &&
            on_fragment_commit && on_output_registered && on_inputs_quiesce &&
            compaction_executor && compaction_executor->route_pipeline() &&
            input_bucket_ids.size() <= kMaxRunGenerationInputs;
        const auto cohort = valid ? bucket_id_allocator->GetCompleteRunsInTier(
            static_cast<uint32_t>(output_tier)) : std::vector<BucketIdAllocator::TierRun>{};
        valid = valid && !cohort.empty() && cohort.size() == input_bucket_ids.size() &&
            bucket_id_allocator->GetPhysicalRunCountInTier(static_cast<uint32_t>(output_tier)) == cohort.size();
        for (const auto& run : cohort)
            valid = valid && std::count(input_bucket_ids.begin(), input_bucket_ids.end(),
                BucketIdAllocator::BucketIdToString(run.id)) == 1;
        if (!valid) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        rewrite_binding = {static_cast<uint16_t>(cohort.front().id), 0,
                           static_cast<uint16_t>(cohort.front().route_value)};
        destination_fold = &rewrite_binding;
    }
    std::vector<uint32_t> consumed_source_levels;
    const bool stable_destination_fold = destination_fold != nullptr &&
        destination_fold->stable_route_value.has_value();
    if (consumed_level_idx >= 0)
        consumed_source_levels.push_back(static_cast<uint32_t>(consumed_level_idx));
    std::vector<uint32_t> fused_source_levels;
    if (source_fusion != nullptr) {
        const auto levels = trl_map ? trl_map->GetLevelLayout() : std::vector<TRLMap::LevelLayout>{};
        fused_source_levels.push_back(source_fusion->upstream_source_level);
        fused_source_levels.insert(fused_source_levels.end(),
            source_fusion->additional_source_levels.begin(), source_fusion->additional_source_levels.end());
        bool valid = consumed_level_idx >= 0 &&
            static_cast<size_t>(consumed_level_idx) < levels.size() &&
            (source_fusion->grouped || source_fusion->additional_source_levels.empty()) &&
            (!source_fusion->grouped || source_fusion->lower_disk_input_count != 0);
        for (size_t i = 0; i < fused_source_levels.size(); ++i)
            valid = valid && fused_source_levels[i] < levels.size() &&
                fused_source_levels[i] != static_cast<uint32_t>(consumed_level_idx) &&
                std::find(fused_source_levels.begin(), fused_source_levels.begin() + i,
                          fused_source_levels[i]) == fused_source_levels.begin() + i;
        if (!valid) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
    }
    if (destination_fold != nullptr && !rewrite_cohort) {
        auto reject = [&](const char* reason) -> std::optional<BucketMetadata> {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] destination-fold rejected: " << reason << '\n';
            });
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        };
        const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
        if (trl_map == nullptr || consumed_level_idx < 0 || consumed_level_idx2 >= 0 ||
            (source_fusion != nullptr && (stable_destination_fold ||
                source_fusion->lower_disk_input_count == 0)) || output_route_value.has_value() ||
            resident_input_value.has_value() || bottom_regeneration_keff != 0 ||
            (memory_inputs != nullptr && !memory_inputs->empty()) ||
            streaming == nullptr || std::strcmp(streaming, "1") != 0 ||
            on_seal_publish == nullptr || on_fragment_commit == nullptr ||
            compaction_executor == nullptr || compaction_executor->route_pipeline() == nullptr ||
            output_tier < 0 ||
            static_cast<size_t>(output_tier) >= bucket_id_allocator->NumTiers() ||
            output_tier_window < 2 ||
            destination_fold->upstream_disk_input_count == 0 ||
            destination_fold->upstream_disk_input_count != input_bucket_ids.size() - 1u) {
            return reject("requires an ordinary disk-only streaming merge and bounded output window");
        }
        const auto levels = trl_map->GetLevelLayout();
        if (static_cast<size_t>(consumed_level_idx) >= levels.size())
            return reject("upstream routing level is absent");
        if (source_fusion != nullptr &&
            (source_fusion->upstream_source_level >= levels.size() ||
             source_fusion->upstream_source_level == static_cast<uint32_t>(consumed_level_idx)))
            return reject("exact-carry upstream routing level is invalid");
        const auto [destination_lo, destination_hi] =
            bucket_id_allocator->TierRange(static_cast<uint32_t>(output_tier));
        const auto destination = std::find_if(levels.begin(), levels.end(),
            [&](const TRLMap::LevelLayout& level) {
                return level.cfg.valueMin == destination_lo &&
                    static_cast<uint64_t>(level.cfg.valueMax) ==
                        static_cast<uint64_t>(destination_lo) + output_tier_window - 1u;
            });
        if (destination_hi <= destination_lo || destination == levels.end() ||
            destination->levelIdx == static_cast<uint32_t>(consumed_level_idx) ||
            std::find(fused_source_levels.begin(), fused_source_levels.end(), destination->levelIdx) !=
                fused_source_levels.end() ||
            bucket_id_allocator->RouteValue(destination_fold->resident_value) < destination_lo ||
            static_cast<uint64_t>(bucket_id_allocator->RouteValue(destination_fold->resident_value)) >
                static_cast<uint64_t>(destination_lo) + output_tier_window - 1u ||
            (stable_destination_fold && output_tier_window >= destination_hi - destination_lo + 1u)) {
            return reject("resident/output must share an existing level with physical generation headroom");
        }
        const auto residents = bucket_id_allocator->GetCompleteRunsInTier(
            static_cast<uint32_t>(output_tier));
        if (residents.empty() || (stable_destination_fold ? residents.size() != output_tier_window
                                                        : residents.size() >= output_tier_window) ||
            std::none_of(residents.begin(), residents.end(), [&](const auto& run) {
                return run.id == destination_fold->resident_value &&
                    (!stable_destination_fold || run.route_value == *destination_fold->stable_route_value);
            }) ||
            bucket_id_allocator->GetPhysicalRunCountInTier(
                static_cast<uint32_t>(output_tier)) != residents.size()) {
            return reject("destination resident identities/counts changed");
        }
        const auto& upstream = levels[static_cast<size_t>(consumed_level_idx)].cfg;
        size_t resident_inputs = 0, upstream_inputs = 0;
        std::vector<uint32_t> input_values;
        input_values.reserve(input_bucket_ids.size());
        for (const auto& id : input_bucket_ids) {
            const uint32_t value = bucket_id_allocator->ParseBucketId(id);
            if (std::find(input_values.begin(), input_values.end(), value) != input_values.end())
                return reject("input values must be distinct");
            input_values.push_back(value);
            if (value == destination_fold->resident_value) ++resident_inputs;
            else if (bucket_id_allocator->RouteValue(value) >= upstream.valueMin &&
                     bucket_id_allocator->RouteValue(value) <= upstream.valueMax) ++upstream_inputs;
            else if (std::any_of(fused_source_levels.begin(), fused_source_levels.end(), [&](uint32_t level) {
                const uint32_t route = bucket_id_allocator->RouteValue(value);
                return route >= levels[level].cfg.valueMin && route <= levels[level].cfg.valueMax;
            }))
                ++upstream_inputs;
            else return reject("input is outside the resident and upstream cohort");
        }
        if (resident_inputs != 1 ||
            upstream_inputs != destination_fold->upstream_disk_input_count)
            return reject("resident/upstream input counts disagree");
        if (UpperCompactionFusionReadChunkBytes(
                source_fusion ? source_fusion->unfused_disk_input_count :
                    destination_fold->upstream_disk_input_count, input_bucket_ids.size(),
                SortedRunReader::ResidentBufferBytes(false)) == 0)
            return reject("ordinary reader allowance cannot fund the resident cursor");
    }
    if (source_fusion != nullptr) {
        const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
        if (trl_map == nullptr || consumed_level_idx < 0 || consumed_level_idx2 >= 0 ||
            output_route_value.has_value() || resident_input_value.has_value() ||
            (memory_inputs != nullptr && !memory_inputs->empty()) ||
            streaming == nullptr || std::strcmp(streaming, "1") != 0 ||
            on_seal_publish == nullptr || on_fragment_commit == nullptr ||
            compaction_executor == nullptr || compaction_executor->route_pipeline() == nullptr ||
            source_fusion->unfused_disk_input_count == 0 ||
            source_fusion->unfused_disk_input_count > input_bucket_ids.size() ||
            (!source_fusion->grouped &&
             source_fusion->unfused_disk_input_count == input_bucket_ids.size()) ||
            source_fusion->upstream_source_level == static_cast<uint32_t>(consumed_level_idx)) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        consumed_source_levels.insert(consumed_source_levels.end(),
            fused_source_levels.begin(), fused_source_levels.end());
        const auto levels = trl_map->GetLevelLayout();
        if (static_cast<size_t>(consumed_level_idx) >= levels.size() ||
            source_fusion->upstream_source_level >= levels.size()) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        const auto& lower = levels[static_cast<size_t>(consumed_level_idx)].cfg;
        size_t lower_inputs = 0, upstream_inputs = 0;
        std::vector<size_t> fused_counts(fused_source_levels.size(), 0);
        for (const auto& id : input_bucket_ids) {
            if (destination_fold != nullptr &&
                bucket_id_allocator->ParseBucketId(id) == destination_fold->resident_value)
                continue; // Already validated as the sole complete destination resident.
            const uint32_t value = bucket_id_allocator->RouteValue(bucket_id_allocator->ParseBucketId(id));
            if (value >= lower.valueMin && value <= lower.valueMax) ++lower_inputs;
            else {
                bool found = false;
                for (size_t i = 0; i < fused_source_levels.size(); ++i) {
                    const auto& upstream = levels[fused_source_levels[i]].cfg;
                    if (value >= upstream.valueMin && value <= upstream.valueMax) {
                        ++upstream_inputs;
                        ++fused_counts[i];
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    error = std::make_error_code(std::errc::invalid_argument);
                    return std::nullopt;
                }
            }
        }
        const size_t expected_lower_inputs = source_fusion->lower_disk_input_count != 0
            ? source_fusion->lower_disk_input_count : source_fusion->unfused_disk_input_count;
        if (lower_inputs != expected_lower_inputs || upstream_inputs == 0 ||
            std::find(fused_counts.begin(), fused_counts.end(), size_t{0}) != fused_counts.end() ||
            (!source_fusion->grouped && source_fusion->lower_disk_input_count != 0 &&
             expected_lower_inputs + 1u != source_fusion->unfused_disk_input_count)) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        if (source_fusion->grouped) {
            // Whole-level retirement is legal only for complete disk cohorts.
            // Recheck the physical-ID set before allocation; a missing cursor
            // must never sweep another run's routes away. Empty intervening
            // levels are allowed, but L0 and the bottom are not grouped here.
            bool valid = output_tier >= 3 &&
                static_cast<size_t>(output_tier) + 1 < bucket_id_allocator->NumTiers();
            uint32_t first_tier = static_cast<uint32_t>(output_tier);
            std::vector<uint32_t> owned_tiers;
            for (uint32_t level : consumed_source_levels) {
                uint32_t tier = 1;
                for (; tier < static_cast<uint32_t>(output_tier); ++tier)
                    if (bucket_id_allocator->TierRange(tier).first == levels[level].cfg.valueMin) break;
                if (tier == static_cast<uint32_t>(output_tier)) { valid = false; break; }
                owned_tiers.push_back(tier);
                first_tier = std::min(first_tier, tier);
                const auto cohort = bucket_id_allocator->GetCompleteRunsInTier(tier);
                valid = valid && !cohort.empty() &&
                    bucket_id_allocator->GetPhysicalRunCountInTier(tier) == cohort.size();
                for (const auto& run : cohort)
                    valid = valid && std::count_if(input_bucket_ids.begin(), input_bucket_ids.end(),
                        [&](const auto& id) { return bucket_id_allocator->ParseBucketId(id) == run.id; }) == 1;
            }
            for (uint32_t tier = first_tier; tier < static_cast<uint32_t>(output_tier); ++tier)
                if (std::find(owned_tiers.begin(), owned_tiers.end(), tier) == owned_tiers.end())
                    valid = valid && bucket_id_allocator->GetPhysicalRunCountInTier(tier) == 0;
            const size_t lower_window = static_cast<size_t>(lower.valueMax) - lower.valueMin + 1;
            valid = valid && source_fusion->unfused_disk_input_count <= lower_window &&
                source_fusion->unfused_disk_input_count <= lower_inputs + 1;
            if (!valid) {
                error = std::make_error_code(std::errc::invalid_argument);
                return std::nullopt;
            }
        }
    }

    if (same_tier_coalescence) {
        const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
        bool valid = trl_map != nullptr && consumed_level_idx >= 0 && consumed_level_idx2 < 0 &&
            output_tier >= 1 && static_cast<size_t>(output_tier) + 1 < bucket_id_allocator->NumTiers() &&
            !output_route_value && !resident_input_value && !source_fusion && !destination_fold &&
            (memory_inputs == nullptr || memory_inputs->empty()) &&
            on_output_registered && on_output_allocated && on_seal_publish && on_fragment_commit &&
            on_route_retirement_begin && on_inputs_quiesce && input_metadata_lookup &&
            compaction_executor && compaction_executor->route_pipeline() &&
            streaming && std::strcmp(streaming, "1") == 0;
        const auto levels = trl_map ? trl_map->GetLevelLayout() : std::vector<TRLMap::LevelLayout>{};
        valid = valid && static_cast<size_t>(consumed_level_idx) < levels.size();
        if (valid) {
            const auto& level = levels[static_cast<size_t>(consumed_level_idx)].cfg;
            const auto range = bucket_id_allocator->TierRange(static_cast<uint32_t>(output_tier));
            const auto cohort = bucket_id_allocator->GetCompleteRunsInTier(static_cast<uint32_t>(output_tier));
            valid = range.first == level.valueMin && output_tier_window >= 3 &&
                output_tier_window == static_cast<uint32_t>(level.valueMax) - level.valueMin + 1u &&
                cohort.size() >= 2 && cohort.size() < output_tier_window &&
                input_bucket_ids.size() == cohort.size() &&
                bucket_id_allocator->GetPhysicalRunCountInTier(static_cast<uint32_t>(output_tier)) == cohort.size();
            for (const auto& run : cohort) {
                valid = valid && run.route_value == run.id && run.id >= level.valueMin && run.id <= level.valueMax &&
                    std::count_if(input_bucket_ids.begin(), input_bucket_ids.end(), [&](const auto& id) {
                        return bucket_id_allocator->ParseBucketId(id) == run.id;
                    }) == 1;
                const auto meta = input_metadata_lookup ? input_metadata_lookup(BucketIdAllocator::BucketIdToString(run.id)) : nullptr;
                valid = valid && meta && !meta->leading_partial && meta->published_key_ranges.empty() &&
                    !meta->sstable_ids.empty();
            }
        }
        if (!valid) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
    }

    // Allocate output bucket ID before touching any source runs.
    std::string output_bucket_id = stable_destination_fold
        ? bucket_id_allocator->AllocateRunGeneration(static_cast<uint32_t>(output_tier),
              *destination_fold->stable_route_value, error, rewrite_cohort)
        : (output_tier >= 0)
        ? bucket_id_allocator->AllocateBucketInTier(static_cast<uint32_t>(output_tier), error,
                                                   output_tier_window)
        : bucket_id_allocator->AllocateBucket(error);
    if (output_bucket_id.empty())
        return std::nullopt;

    struct ReleaseGuard {
        BucketIdAllocator* alloc = nullptr;
        std::string bucket_id;
        bool committed = false;
        ~ReleaseGuard() {
            if (!committed && alloc && !bucket_id.empty())
                alloc->ReleaseBucket(alloc->ParseBucketId(bucket_id));
        }
    } release_guard;
    release_guard.alloc = bucket_id_allocator;
    release_guard.bucket_id = output_bucket_id;

    if (on_output_allocated && !on_output_allocated(output_bucket_id)) {
        error = std::make_error_code(
            std::errc::resource_unavailable_try_again);
        return std::nullopt;
    }
    axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
        log << "[tiering] alloc-out " << output_bucket_id << std::endl;
    });
    const uint32_t output_id = bucket_id_allocator->ParseBucketId(output_bucket_id);

    // Seq range for the compacted run (union of input runs).
    uint64_t min_seq = 0, max_seq = 0;
    bool first = true;
    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        auto range = bucket_id_allocator->GetRunSeqRange(id);
        if (!range) {
            LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[compact-enoent] stage=seq-range input=" << bid
                          << " id=" << id << " inputs=[";
                for (const auto& x : input_bucket_ids) log << " " << x;
                log << " ] output=" << output_bucket_id << std::endl;
            });
            error = std::make_error_code(std::errc::no_such_file_or_directory);
            return std::nullopt;
        }
        if (first) {
            min_seq = range->first;
            max_seq = range->second;
            first = false;
        } else {
            if (range->first < min_seq) min_seq = range->first;
            if (range->second > max_seq) max_seq = range->second;
        }
    }
    if (memory_inputs != nullptr) {
        for (const CompactionMemtableInput& input : *memory_inputs) {
            if (first) {
                min_seq = input.min_seq;
                max_seq = input.max_seq;
                first = false;
            } else {
                min_seq = std::min(min_seq, input.min_seq);
                max_seq = std::max(max_seq, input.max_seq);
            }
        }
    }

    if (retention) {
        if (retention->HasReaders()) compaction_filters = nullptr;
        tombstone_gc_before = std::min(tombstone_gc_before, retention->OldestReadBefore());
        if (!retention->NeedsHistoryForRun(max_seq)) retention = nullptr;
    }

    // Discover each input run's files once, up front: the merge body opens
    // its readers from these paths, and the commit tail below deletes exactly
    // these paths (never a re-scan -- the directory has moved on by then).
    std::vector<PartitionInputRun> input_runs;
    std::vector<std::shared_ptr<const BucketMetadata>> input_metadata;
    size_t memory_shard_count = 0;
    if (memory_inputs != nullptr) {
        for (const auto& input : *memory_inputs)
            memory_shard_count += input.memtables.size();
    }
    input_runs.reserve(input_bucket_ids.size() + memory_shard_count);
    uint32_t output_record_format = memory_shard_count != 0 || retention
        ? kTypedRecordFormat : kLegacyRecordFormat;
    input_metadata.reserve(input_bucket_ids.size());
    for (size_t input_idx = 0; input_idx < input_bucket_ids.size(); ++input_idx) {
        const std::string& bucket_id = input_bucket_ids[input_idx];
        PartitionInputRun run;
        std::shared_ptr<const BucketMetadata> published_source;
        if (input_metadata_lookup != nullptr)
            published_source = input_metadata_lookup(bucket_id);
        std::shared_ptr<const BucketMetadata> source_meta;
        if (published_source != nullptr &&
            published_source->bucket_id == bucket_id &&
            (!published_source->sstable_ids.empty() || published_source->range_tombstones)) {
            source_meta = std::move(published_source);
        } else {
            BucketMetadata loaded;
            error = loaded.load_from_disk(data_directory, bucket_id);
            if (!error && (!loaded.sstable_ids.empty() || loaded.range_tombstones)) {
                source_meta = std::allocate_shared<BucketMetadata>(
                    BucketMetadataAllocator<BucketMetadata>{},
                    std::move(loaded));
            }
        }
        if (error || source_meta == nullptr ||
            (source_meta->sstable_ids.empty() && !source_meta->range_tombstones)) {
            LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[compact-enoent] stage=discover input=" << bucket_id
                          << " inputs=[";
                for (const auto& x : input_bucket_ids) log << " " << x;
                log << " ] output=" << output_bucket_id
                          << " error=" << error.message() << std::endl;
            });
            return std::nullopt;
        }
        run.vpmeta_path = data_directory + "/" + bucket_id + ".vpmeta";
        run.skip_leading_partial = source_meta->leading_partial;
        run.record_format = source_meta->record_format;
        run.page_format = source_meta->page_format;
        run.checksum_kind = source_meta->checksum_kind;
        run.record_base_seq = source_meta->record_base_seq;
        auto source_extents = std::allocate_shared<SstableReadExtents>(
            BucketMetadataAllocator<SstableReadExtents>{});
        error = source_meta->BuildSstableReadExtents(source_extents.get());
        if (error) return std::nullopt;
        run.source_extents = std::move(source_extents);
        output_record_format = std::max(output_record_format, run.record_format);
        const auto source_sequence_range = bucket_id_allocator->GetRunSeqRange(
            bucket_id_allocator->ParseBucketId(bucket_id));
        run.legacy_sequence = source_sequence_range ? source_sequence_range->second : input_idx;
        if (memory_inputs != nullptr && !memory_inputs->empty()) {
            const auto range = bucket_id_allocator->GetRunSeqRange(
                bucket_id_allocator->ParseBucketId(bucket_id));
            if (!range.has_value()) {
                error = std::make_error_code(std::errc::no_such_file_or_directory);
                return std::nullopt;
            }
            run.recency_rank = range->second;
        } else {
            // Preserve the established caller-ordered semantics for ordinary
            // disk-only compactions.
            run.recency_rank = input_idx;
        }
        for (uint64_t sid : source_meta->sstable_ids) {
            run.sst_paths.push_back(SstablePath(data_directory, bucket_id, sid,
                                               source_meta->file_number));
        }
        input_runs.push_back(std::move(run));
        input_metadata.push_back(std::move(source_meta));
    }
    const size_t disk_input_count = input_runs.size();
    const VersionRetention merge_retention;
    bool merges = std::any_of(input_metadata.begin(), input_metadata.end(),
        [](const auto& metadata) { return metadata->has_merge_operands != 0; });
    if (memory_inputs)
        for (const auto& input : *memory_inputs)
            for (const auto* table : input.memtables) merges |= table->HasMergeOperands();
    // Even without readers an operand is not a complete value. Keep its
    // chain through the first base/tombstone across every contributing run.
    if (!retention && merges) retention = &merge_retention;
    std::vector<RangeTombstoneSource> range_sources;
    for (const auto& md : input_metadata)
        if (md->range_tombstones) range_sources.push_back({&md->range_tombstones->index(), 0});
    if (memory_inputs)
        for (const auto& input : *memory_inputs)
            for (const auto* table : input.memtables)
                if (!table->RangeTombstones().empty())
                    range_sources.push_back({&table->RangeTombstones(), table->SequenceBase()});
    RangeTombstoneImage::Ptr range_coverage;
    size_t range_workspace_limit = 128;
    for (const auto& source : range_sources) {
        const size_t bytes = source.index->RequestedBytes();
        if (bytes > (SIZE_MAX - range_workspace_limit) / 3) {
            error = std::make_error_code(std::errc::file_too_large);
            return std::nullopt;
        }
        range_workspace_limit += 3 * bytes;
    }
    if (!range_sources.empty()) {
        const auto status = MergeRangeTombstoneImages(
            range_sources, range_workspace_limit, 0, &range_coverage);
        if (!status.ok()) {
            error = status.IsBusy() ? std::make_error_code(std::errc::not_enough_memory)
                                    : std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
    }
    const uint64_t merge_before = tombstone_gc_before;
    if (!compaction_filters && !range_coverage && std::none_of(input_metadata.begin(), input_metadata.end(),
            [](const auto& metadata) { return metadata->has_point_deletions != 0; }))
        tombstone_gc_before = 0;
    const bool may_discard = tombstone_gc_before != 0 || range_coverage != nullptr;
    std::vector<std::vector<MemtableSnapshot>> memory_snapshots;
    uint64_t memory_record_count = 0;
    uint64_t memory_estimated_bytes = 0;
    if (memory_inputs != nullptr) {
        memory_snapshots.reserve(memory_inputs->size());
        for (size_t set_idx = 0; set_idx < memory_inputs->size(); ++set_idx) {
            const auto& input = (*memory_inputs)[set_idx];
            try {
                if (sort_executor != nullptr)
                    memory_snapshots.push_back(
                        sort_executor->BuildSortedSnapshots(input.memtables, nullptr, retention));
                else {
                    memory_snapshots.emplace_back();
                    auto& set = memory_snapshots.back();
                    set.reserve(input.memtables.size());
                    for (Memtable* memtable : input.memtables)
                        set.push_back(retention ? memtable->SnapshotSortedWithHistory(*retention)
                                                : memtable->SnapshotSorted());
                }
            } catch (const std::bad_alloc&) {
                error = std::error_code(ENOMEM, std::system_category());
                return std::nullopt;
            }
            if (retention) {
                for (const auto& snapshot : memory_snapshots.back())
                    for (const auto& record : snapshot)
                        memory_estimated_bytes += static_cast<uint64_t>(record.key().len) +
                            record.value().len + 20;
            } else for (Memtable* memtable : input.memtables)
                memory_estimated_bytes += memtable->GetSize();
            for (const MemtableSnapshot& snapshot : memory_snapshots.back()) {
                memory_record_count += snapshot.size();
                PartitionInputRun run;
                run.memory_snapshot = &snapshot;
                run.recency_rank = input.max_seq;
                input_runs.push_back(std::move(run));
            }
        }
    }

    uint16_t output_bucket_uint16 = BucketIdToNumber(output_bucket_id);
    const uint16_t route_output_num = stable_destination_fold
        ? *destination_fold->stable_route_value
        : output_route_value.value_or(output_bucket_uint16);
    // A whole-cohort fast path can retire route ownership without reconstructing
    // any point hashes. Restrict it to complete ordinary source levels (and the
    // stable bottom, when included); a selected resident or fused memory cohort
    // keeps the normal exact-provenance merge. This changes no level geometry.
    // A marker-only cohort has no point provenance to transfer, even while
    // retention pins its range image. An earlier merge can also leave an empty
    // SST after marker GC. Metadata only nominates that case; the bounded reader
    // below verifies emptiness before selecting the durable empty-output path.
    const bool empty_point_candidate = std::all_of(input_metadata.begin(), input_metadata.end(),
        [](const auto& metadata) {
            return metadata->chunks.empty() && metadata->fence_pointers_raw.empty();
        });
    bool whole_run_deletion = ((!retention && range_coverage) || empty_point_candidate) &&
        trl_map && consumed_level_idx >= 0 &&
        !source_fusion && !destination_fold && !same_tier_coalescence &&
        input_bucket_ids.size() <= kMaxRunGenerationInputs &&
        (!memory_inputs || memory_inputs->empty());
    std::vector<std::pair<uint32_t, uint64_t>> whole_run_levels;
    uint64_t whole_run_boundary_records = 0, whole_run_pages = 0;
    if (whole_run_deletion) {
        whole_run_levels.push_back({static_cast<uint32_t>(consumed_level_idx), 0});
        if (consumed_level_idx2 >= 0 && consumed_level_idx2 != consumed_level_idx)
            whole_run_levels.push_back({static_cast<uint32_t>(consumed_level_idx2), 0});
        trl_map->DrainInsertDelta();
        auto freeze = trl_map->AcquireSweepWidthFreeze();
        const auto layout = trl_map->GetLevelLayout();
        for (auto& [level, count] : whole_run_levels) {
            if (level >= layout.size()) { whole_run_deletion = false; break; }
            const auto& cfg = layout[level].cfg;
            const auto in_level = [&](uint16_t value) {
                return value >= cfg.valueMin && value <= cfg.valueMax;
            };
            // Physical bottom generations share a stable value: a value count
            // alone cannot prove that an outside fragment is also consumed.
            for (const auto& id : bucket_id_allocator->GetRecencyOrder()) {
                uint16_t value = static_cast<uint16_t>(bucket_id_allocator->RouteValue(
                    bucket_id_allocator->ParseBucketId(id)));
                if (output_route_value && value >= *output_route_value &&
                    value <= static_cast<uint32_t>(*output_route_value) + 2)
                    value = *output_route_value;
                if (in_level(value) &&
                    std::find(input_bucket_ids.begin(), input_bucket_ids.end(), id) ==
                        input_bucket_ids.end()) whole_run_deletion = false;
            }
            std::vector<uint16_t> values;
            for (const auto& id : input_bucket_ids) {
                uint16_t value = static_cast<uint16_t>(bucket_id_allocator->RouteValue(
                    bucket_id_allocator->ParseBucketId(id)));
                if (output_route_value && value >= *output_route_value &&
                    value <= static_cast<uint32_t>(*output_route_value) + 2)
                    value = *output_route_value;
                if (in_level(value)) values.push_back(value);
            }
            std::sort(values.begin(), values.end());
            values.erase(std::unique(values.begin(), values.end()), values.end());
            count = trl_map->GetLevelPackedEntryCount(level);
            if (trl_map->CountPackedEntriesForValuesWidthFrozen(values) != count)
                whole_run_deletion = false;
        }
    }
    if (whole_run_deletion) {
        for (size_t i = 0; i < disk_input_count; ++i) {
            if (!CanDiscardWholePointRun(input_runs[i], *input_metadata[i],
                    range_coverage ? &range_coverage->index() : nullptr, retention != nullptr, optional_io,
                    whole_run_boundary_records, error)) {
                if (error) return std::nullopt;
                whole_run_deletion = false;
                break;
            }
            for (const auto& chunk : input_metadata[i]->chunks)
                whole_run_pages += chunk.end_page_index - chunk.start_page_index;
        }
    }
    if (whole_run_deletion)
        for (auto& input : input_runs) input.discard_entire_run = true;
    const bool upper_route_transfer =
        !whole_run_deletion && trl_map != nullptr && (consumed_level_idx >= 0 || rewrite_cohort) &&
        consumed_level_idx2 < 0 && !output_route_value.has_value();
    // A bottom fold already has a stable route identity for the resident run.
    // Keep the source level authoritative until the complete output is
    // published. The merge inserts one route only for keys absent from the
    // resident bottom; publication is then the safe boundary for clearing the
    // consumed source slot in one operation.
    const bool bottom_route_transfer =
        !whole_run_deletion && trl_map != nullptr && consumed_level_idx >= 0 &&
        consumed_level_idx2 >= 0 && output_route_value.has_value();
    size_t physical_bottom_inputs = 0;
    if (bottom_route_transfer) {
        for (const std::string& bucket_id : input_bucket_ids) {
            const uint16_t value = BucketIdToNumber(bucket_id);
            if (value >= *output_route_value &&
                value <= static_cast<uint16_t>(*output_route_value + 2))
                ++physical_bottom_inputs;
        }
    }
    if (upper_route_transfer || bottom_route_transfer)
        trl_map->DrainInsertDelta();
    if (upper_route_transfer) {
        for (uint32_t source_level : consumed_source_levels)
            if (trl_map->MinLiveKnownBits(source_level) == 0 &&
                trl_map->GetLevelPackedEntryCount(source_level) != 0) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: upper source has no packed information"
                              << std::endl;
                });
                std::abort();
            }
    }
    struct OutputValueReadGuard {
        TRLMap* map;
        uint16_t value;
        bool active = false;
        ~OutputValueReadGuard() {
            if (map != nullptr && active) map->SetValueReadSuppressed(value, false);
        }
    } output_value_read_guard{trl_map, route_output_num};
    if (trl_map != nullptr && !output_route_value.has_value() && !stable_destination_fold) {
        // Fresh bucket: replenish its lookahead width before any entries are
        // written under it (regeneration; see docs/trlmap_lookahead_registry.md).
        // The merge body re-witnesses every surviving output key and persists
        // its full 64-bit hash.  Therefore the destination is a fresh witness,
        // not a bounded transfer of the source fingerprint.  Capping this new
        // value at MinLiveKnownBits(source) caused repeated upper compactions
        // to carry width debt forward until L5 values retained only 0-1 bits
        // (configured K=31, effective K=24.3, 0.42 false candidates/Get).
        // Source width is used only to identify/remove the old routes below.
        trl_map->NotifyBucketCreated(route_output_num);
        trl_map->SetValueReadSuppressed(route_output_num, true);
        output_value_read_guard.active = true;
    }
    // Input bucket numbers for the inline route flip (see flush_seg_hashes).
    std::vector<uint16_t> flip_inputs;
    std::vector<uint8_t> routed_inputs;
    if (trl_map != nullptr) {
        flip_inputs.reserve(input_runs.size());
        routed_inputs.reserve(input_runs.size());
        for (const std::string& bid : input_bucket_ids) {
            uint16_t value = static_cast<uint16_t>(
                bucket_id_allocator->RouteValue(BucketIdToNumber(bid)));
            // Every physical generation of the value-less bottom decodes to
            // its one stable route identity. Recovery can expose two physical
            // fragments after an interrupted progressive fold; provenance for
            // both must therefore retire that stable value, not their file ID.
            if (output_route_value.has_value() &&
                value >= *output_route_value &&
                value <= static_cast<uint16_t>(*output_route_value + 2))
                value = *output_route_value;
            flip_inputs.push_back(value);
            routed_inputs.push_back(1);
        }
        while (flip_inputs.size() < input_runs.size()) {
            flip_inputs.push_back(0);
            routed_inputs.push_back(0);
        }
    }
    RouteTransientBudget route_transient_budget;
    uint64_t inline_journal_limit_bytes = 0;
    uint64_t inline_working_fixed_reserve_bytes = 0;
    const size_t route_worker_capacity =
        compaction_executor != nullptr &&
                compaction_executor->route_pipeline() != nullptr
            ? compaction_executor->route_pipeline()->worker_count()
            : 1u;
    if (upper_route_transfer || bottom_route_transfer) {
        route_transient_budget = BuildRouteTransientBudget(
            *trl_map, flip_inputs, routed_inputs, route_output_num,
            consumed_level_idx, consumed_level_idx2, rewrite_cohort);
        if (source_fusion != nullptr && source_fusion->lower_disk_input_count == 0) {
            // All mutated levels participate in telemetry/ownership, but the
            // additional full+full source does NOT buy extra transient RAM.
            // Exact-K instead owns the missing ordinary run's entries in the
            // upper level: retain the deduplicated physical-level union from
            // BuildRouteTransientBudget, with one bit per owned entry once.
            const uint64_t upstream_entries = trl_map->GetLevelPackedEntryCount(
                source_fusion->upstream_source_level);
            if (upstream_entries >= route_transient_budget.involved_entries)
                throw std::logic_error("invalid fused route population");
            const uint64_t ordinary_entries =
                route_transient_budget.involved_entries - upstream_entries;
            const uint64_t ordinary_bits = ordinary_entries * kRouteTransientBitsPerEntry;
            route_transient_budget.bytes = ordinary_bits / 8u +
                static_cast<uint64_t>((ordinary_bits & 7u) != 0);
        }
        const size_t route_mask_bytes = (flip_inputs.size() + static_cast<size_t>(may_discard) + 7u) / 8u;
        inline_journal_limit_bytes = InlineJournalLimitForBudget(
            route_transient_budget.bytes, route_mask_bytes,
            route_worker_capacity, &inline_working_fixed_reserve_bytes);
    }
    // A disk-only whole-level transfer whose complete exact route journal no
    // longer fits the established in-memory journal bound uses key-range
    // epochs. Each merge epoch durably publishes its covered output range,
    // hands a high-hash-partitioned exact-provenance stream to the route pool,
    // and returns to producing the next epoch. This includes the giant upper
    // fold created immediately after geometric deepening; restricting epochs
    // to the physical bottom merely moved the same route serialization one
    // level upward. Small upper folds retain the cheaper in-memory frontier
    // protocol. This is a representation-capacity decision, not a size-tuning
    // threshold: once the exact journal cannot fit, external epochs are the
    // bounded representation. They introduce neither item-scaled RAM nor a
    // live dependency on persistence-only .trl witnesses.
    //
    // An interrupted fold exposes two physical bottom fragments. Its uncovered
    // range needs the pre-crash two-way transition, which cannot be represented
    // while a third output is partial, so that rare recovery fold stays on the
    // complete-output exact protocol. Legacy direct callers do likewise.
    const size_t exact_route_record_bytes =
        sizeof(uint64_t) + (flip_inputs.size() + static_cast<size_t>(may_discard) + 7u) / 8u;
    const uint64_t upper_source_routes = upper_route_transfer && consumed_level_idx >= 0
        ? trl_map->GetLevelPackedEntryCount(
              static_cast<size_t>(consumed_level_idx))
        : 0;
    const uint64_t upper_route_journal_bytes =
        upper_source_routes > UINT64_MAX / exact_route_record_bytes
            ? UINT64_MAX
            : upper_source_routes * exact_route_record_bytes;
    const bool upper_requires_external_epochs = upper_route_transfer &&
        (inline_journal_limit_bytes < exact_route_record_bytes ||
         upper_source_routes >
             inline_journal_limit_bytes / exact_route_record_bytes);
    const bool external_route_candidate =
        (same_tier_coalescence || destination_fold != nullptr || source_fusion != nullptr ||
         upper_requires_external_epochs ||
         (bottom_route_transfer && physical_bottom_inputs <= 1)) &&
        memory_record_count == 0 && on_fragment_commit != nullptr &&
        compaction_executor != nullptr &&
        compaction_executor->route_pipeline() != nullptr;
    const char* streaming_env = std::getenv("AXIOM_ROUTE_STREAMING");
    // Same-level maintenance cannot defer retirement to a source-level reset:
    // its output still lives in that level. Use the existing bounded exact
    // protocol for this operation, without changing any engine setting.
    const bool streaming_route_transfer = rewrite_cohort || (external_route_candidate &&
        on_seal_publish != nullptr && streaming_env != nullptr &&
        std::strcmp(streaming_env, "1") == 0);
    if (source_fusion != nullptr && !streaming_route_transfer)
        throw std::logic_error("upper fusion requires bounded streaming retirement");
    // A fresh-value destination fold rewrites resident-only keys too. Such
    // output has no deferred upstream contributor, so it must never enter the
    // deferred-source protocol (which requires inserted <= deferred routes).
    // Streaming replaces every exact contributor in the same bounded domain,
    // including the old resident value, and resets only the empty upstream.
    if (destination_fold != nullptr && !streaming_route_transfer)
        throw std::logic_error("destination fold requires bounded streaming retirement");
    if (same_tier_coalescence && !streaming_route_transfer)
        throw std::logic_error("same-tier coalescence requires bounded streaming retirement");
    const bool route_epoch_transfer =
        external_route_candidate && !streaming_route_transfer;
    const size_t inline_producer_hint = compaction_executor != nullptr
        ? compaction_executor->partition_parallelism()
        : static_cast<size_t>(std::max(1, merge_partitions));
    const bool inline_can_fund_producers =
        exact_route_record_bytes != 0 &&
        inline_producer_hint <=
            UINT64_MAX / exact_route_record_bytes &&
        inline_journal_limit_bytes / 2u >=
            inline_producer_hint * exact_route_record_bytes;
    const bool inline_route_transfer = streaming_route_transfer || (
        !route_epoch_transfer &&
        (upper_route_transfer ||
         (bottom_route_transfer && physical_bottom_inputs <= 1)) &&
        on_seal_publish != nullptr && inline_can_fund_producers);
    const bool whole_source_level_retirement =
        consumed_level_idx >= 0 && !streaming_route_transfer &&
        (inline_route_transfer || route_epoch_transfer);
    const bool exact_route_retirement =
        (upper_route_transfer || bottom_route_transfer) &&
        !inline_route_transfer && !route_epoch_transfer;
    const uint64_t route_epoch_memory_limit_bytes = external_route_candidate
        ? std::max(route_transient_budget.bytes,
                   kExternalRouteTransientMinimumBytes)
        : route_transient_budget.bytes;
    // ── IN-PLACE BOTTOM RELABEL (opt-in: AXIOM_TRLMAP_RELABEL=1) ────────────────────────
    // The bottom's resident half is consumed ENTIRELY by this merge, its entries carry no
    // value bits (the id is cfg.valueMin), and MEASURED at 100M the destination's geometry
    // equals the source's (bsp27/la5 both ends) with 90.8% of its population already
    // resident. So instead of inserting a route per output key into the spare half and
    // wiping this one, we retarget this level at the output id in O(1) at commit -- inside
    // the window where BOTH the registered output and the not-yet-deleted inputs are
    // readable, so no route ever names absent data.
    //
    // resident_input_idx names that run among the inputs; its keys must NOT be staged for
    // insertion (the relabel already retargets them, a second entry would duplicate).
    int resident_input_idx = -1;
    // ─── ESTIMATOR A wiring (measurement only, runs with relabel DISABLED) ──────────────
    // Identify the resident bottom run among the inputs by its bucket id, so the body can
    // count how many output keys it already carried. That count is the EXACT overlap:
    //   n_output = n_res + n_batch - overlap
    // with no dedup ratio and no FPR correction. Compare it against the ratio the sizing
    // actually used to see how wrong that ratio was.
    int overlap_input_idx = -1;
    const std::optional<uint16_t> physical_resident = stable_destination_fold
        ? std::optional<uint16_t>(destination_fold->resident_value) : resident_input_value;
    if (physical_resident.has_value()) {
        for (size_t i = 0; i < input_bucket_ids.size(); ++i) {
            // resident_input_value names the PHYSICAL bottom generation. Its
            // routing value has already been canonicalized to the stable
            // bottom identity in flip_inputs, so comparing against that vector
            // fails for physical generations +1/+2 after crash recovery.
            if (BucketIdToNumber(input_bucket_ids[i]) == *physical_resident) {
                overlap_input_idx = static_cast<int>(i);
                resident_input_idx = static_cast<int>(i);
                break;
            }
        }
        if (resident_input_idx < 0) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: resident bottom input not found"
                          << std::endl;
            });
            std::abort();
        }
    }
    const std::vector<uint16_t> no_body_flip_inputs;
    const std::vector<uint16_t>& body_flip_inputs =
        inline_route_transfer ? no_body_flip_inputs : flip_inputs;
    // Exact retirement still emits the output witness used by crash recovery.
    const bool emit_transfer_trl = whole_run_deletion || inline_route_transfer ||
        route_epoch_transfer || exact_route_retirement ||
        !(trl_map != nullptr && consumed_level_idx >= 0 && output_tier >= 0);
    const auto t_f1 = std::chrono::steady_clock::now();  // alloc+seq+discover+notify

    // A stable bottom value is never recreated, so bitspace widens cannot rely
    // on bucket-id turnover to replenish its lookahead width.  The merge already
    // streams every resident hash: open a mixed-width epoch and re-witness those
    // resident entries in place while newcomers are inserted normally.
    bool refresh_resident_routes = false;
    std::vector<uint16_t> refresh_source_values;
    bool refresh_source_routes = false;
    if (stable_destination_fold) {
        // Re-witness ONLY the selected value. The other resident's entries,
        // width ledger and ownership are not part of this refresh epoch.
        const auto layout = trl_map->GetLevelLayout();
        const auto level = std::find_if(layout.begin(), layout.end(), [&](const auto& candidate) {
            return route_output_num >= candidate.cfg.valueMin && route_output_num <= candidate.cfg.valueMax;
        });
        if (level == layout.end()) throw std::logic_error("selected generation has no route level");
        if (trl_map->GetValueWidth(route_output_num) < level->cfg.lookaheadBits) {
            if (!trl_map->BeginValueWidthRefresh(route_output_num)) {
                error = std::make_error_code(std::errc::resource_unavailable_try_again);
                return std::nullopt;
            }
            refresh_resident_routes = true;
        }
    }
    if (!whole_run_deletion && trl_map != nullptr && resident_input_value.has_value()) {
        const uint32_t bottom_level = static_cast<uint32_t>(consumed_level_idx2);
        // Refresh consumes packed old-generation entries.  A bounded tail may
        // still be readable from the insert delta after the preceding fold;
        // make it packed before taking the resident count and opening the
        // mixed-width epoch.  Once this merge starts, every bottom newcomer is
        // full-width, so no old-generation bottom route can enter the delta.
        trl_map->DrainInsertDelta();
        // Size from the resident population that exists NOW, never from a
        // duplicate-laden resident+source projection.  The next fold catches
        // up any growth after its exact committed count is known.
        const uint64_t resident_routes =
            trl_map->GetLevelPackedEntryCount(bottom_level);
        // Capacity is based only on resident entries above: allocating for a
        // resident+source projection would turn on-disk version inflation into
        // RAM inflation. Field width is different: it allocates no routes, and
        // its probability contract must cover every source route that can
        // become a genuine bottom newcomer.  resident+source is therefore the
        // safe no-replay upper bound; overlap may buy a conservative integral
        // bit, but can never make the configured FPR silently fail.
        uint64_t contract_routes = resident_routes;
        if (consumed_level_idx >= 0 &&
            static_cast<uint32_t>(consumed_level_idx) != bottom_level) {
            const uint64_t source_routes = trl_map->GetLevelPackedEntryCount(
                static_cast<uint32_t>(consumed_level_idx));
            contract_routes = source_routes > UINT64_MAX - contract_routes
                                  ? UINT64_MAX
                                  : contract_routes + source_routes;
        }
        const uint32_t desired_keff = bottom_regeneration_keff != 0
            ? bottom_regeneration_keff
            : trl_map->ContractKeffForLevel(
                  bottom_level, contract_routes,
                  consumed_level_idx >= 0
                      ? std::vector<uint32_t>{
                            static_cast<uint32_t>(consumed_level_idx)}
                      : std::vector<uint32_t>{});
        uint32_t established_keff = 0;
        const auto capacity = trl_map->PrepareLevelCapacityForRegeneration(
            bottom_level, resident_routes, desired_keff,
            &established_keff);
        if (capacity != TRLMap::RegenerationCapacityResult::kReady) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: bottom resident geometry is undersized"
                          << " desired-keff=" << desired_keff
                          << " status="
                          << (capacity ==
                                      TRLMap::RegenerationCapacityResult::kDeferred
                                  ? "deferred" : "impossible")
                          << std::endl;
            });
            std::abort();
        }
        // This merge re-witnesses every resident and incoming key from disk,
        // so it is a regeneration boundary: unlike a packed-only transfer it
        // can and must repay K consumed by earlier quotient widens.
        const uint32_t resident_keff = trl_map->MinLiveKnownBits(bottom_level);
        const auto bottom_geom = trl_map->GetLevelLayout();
        // A covering delete can leave a legal, physically empty resident.
        // No absent witness constrains the information carried by newcomers.
        uint32_t available_keff = resident_routes == 0 ? 64 : resident_keff;
        uint32_t incoming_keff = 0;
        if (consumed_level_idx >= 0 &&
            static_cast<uint32_t>(consumed_level_idx) != bottom_level) {
            const uint32_t source_keff = trl_map->MinLiveKnownBits(
                static_cast<uint32_t>(consumed_level_idx));
            const uint64_t source_routes = trl_map->GetLevelPackedEntryCount(
                static_cast<uint32_t>(consumed_level_idx));
            incoming_keff = source_keff;
            if (available_keff == 0 || (source_keff == 0 && source_routes != 0)) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: bottom transfer generation has no "
                                 "packed information" << std::endl;
                });
                std::abort();
            }
            if (source_routes != 0)
                available_keff = std::min(available_keff, source_keff);
        }
        const uint32_t keff = established_keff;
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] bottom live-stream contract resident="
                      << resident_routes << " bound=" << contract_routes
                      << " desired-keff=" << desired_keff
                      << " resident-keff=" << resident_keff
                      << " resident-bsp="
                      << static_cast<unsigned>(bottom_geom[bottom_level].cfg.bitSpacePower)
                      << " resident-field="
                      << static_cast<unsigned>(bottom_geom[bottom_level].cfg.lookaheadBits)
                      << " resident-width="
                      << static_cast<unsigned>(trl_map->GetValueWidth(route_output_num))
                      << " incoming-keff=" << incoming_keff
                      << " available-keff=" << available_keff
                      << " keff=" << keff << std::endl;
        });
        if (keff > 0) trl_map->SetLevelEffectiveK(bottom_level, keff);
        const uint32_t widened_resident_keff = trl_map->MinLiveKnownBits(bottom_level);
        refresh_resident_routes =
            trl_map->ValueWidthRefreshActive(route_output_num);
        if (resident_routes != 0 && widened_resident_keff < keff && !refresh_resident_routes) {
            if (!trl_map->BeginValueWidthRefresh(route_output_num)) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: cannot begin resident full-hash K refresh"
                              << " value=" << route_output_num
                              << " current-k=" << widened_resident_keff
                              << " desired-k=" << keff << std::endl;
                });
                std::abort();
            }
            refresh_resident_routes = true;
        }
    }
    // Inline relocation reuses one resident witness for every published stable
    // output and inserts only newcomers. In a mixed-width epoch it rewrites the
    // retained old-prefix witness once at the chunk frontier, then retires only
    // redundant resident contributors. That complete regeneration replaces the
    // separate point refresher, which would race exact retirement for the same
    // anonymous witnesses. Keep refresh_resident_routes true so the epoch is
    // closed after the route batch drains, but do not run body refreshes.
    const bool body_refresh_resident_routes =
        refresh_resident_routes && !inline_route_transfer &&
        !route_epoch_transfer;
    CompactionReadPipeline* cooperative_read_pipeline = nullptr;
    if (compaction_executor != nullptr &&
        compaction_executor->read_pipeline() != nullptr &&
        compaction_executor->read_pipeline()->available()) {
        cooperative_read_pipeline = compaction_executor->read_pipeline();
    }
    bool reader_prefetch = compaction_executor == nullptr ||
                           cooperative_read_pipeline != nullptr;
    // ---- Stage B cooperative range planning (docs/partitioned_merges.md) ----
    // Every input chunk represents approximately the same amount of physical
    // data. Pool all of their ordered fence separators and select weighted
    // quantiles from that empirical distribution. Unlike the former
    // largest-input/SST-only planner, this can divide the common L0 case where
    // every source is one SST, and weights a hot key range once per input that
    // actually contains data there.
    //
    // Separators are search-safe prefixes produced from the first key of the
    // next chunk. A key equal to a selected separator belongs to exactly the
    // lower-inclusive range on its right. Completion order is irrelevant:
    // fragment ordinal remains key order and is the only order used at commit.
    int P_eff = 1;
    std::vector<std::vector<uint8_t>> splitters;
    std::vector<std::vector<std::vector<uint8_t>>> input_first_keys;
    const size_t merge_workers = compaction_executor != nullptr
        ? compaction_executor->partition_parallelism()
        : static_cast<size_t>(std::max(1, merge_partitions));
    // An external route epoch is already outside the in-memory representation;
    // let it use the executor which owns the work. Database population does
    // not select a different pre-tuned range shape.
    const size_t aggregate_range_workers = compaction_executor != nullptr
        ? compaction_executor->thread_count() : merge_workers;
    const bool weighted_reader_buffers = source_fusion != nullptr &&
        source_fusion->lower_disk_input_count != 0 &&
        disk_input_count <= detail::WeightedReaderBufferPlan::kMaxInputs;
    uint64_t range_input_bytes = 0;
    if (streaming_route_transfer) {
        for (size_t i = 0; i < input_metadata.size(); ++i) {
            const auto& metadata = input_metadata[i];
            for (const auto& chunk : metadata->chunks) {
                const uint64_t pages = chunk.end_page_index > chunk.start_page_index
                    ? chunk.end_page_index - chunk.start_page_index : 0;
                if (weighted_reader_buffers) {
                    auto& weight = input_runs[i].reader_page_weight;
                    weight = pages > UINT64_MAX - weight ? UINT64_MAX : weight + pages;
                }
                const unsigned __int128 bytes =
                    static_cast<unsigned __int128>(pages) * kPageSize + range_input_bytes;
                range_input_bytes = bytes > UINT64_MAX
                    ? UINT64_MAX : static_cast<uint64_t>(bytes);
            }
        }
    }
    const ExternalRouteEpochPlan route_epoch_plan = PlanExternalRouteEpoch(
        merge_workers, aggregate_range_workers, range_input_bytes);
    size_t desired_partitions = whole_run_deletion ? 1 : external_route_candidate
        ? route_epoch_plan.desired_partitions : merge_workers;
    // These owners exist for EVERY ordinal, including queued ranges. The
    // existing4KiB controls cover queue/frontier objects, not PartitionOutput's
    // large fixed legacy arrays. Charge those arrays, per-part metadata owners,
    // and the two per-input count/progress arrays explicitly. Streaming source
    // views are built only inside an executing task below, never for all P.
    const unsigned __int128 ordinal_controls =
        sizeof(PartitionOutput) + sizeof(InlineRouteTransfer::PerPart) + 1024u +
        static_cast<unsigned __int128>(input_runs.size()) * 2u * sizeof(uint64_t);
    if (ordinal_controls > UINT64_MAX - 4095u)
        throw std::length_error("range ordinal controls overflow");
    uint64_t stream_ordinal_extra_bytes =
        (static_cast<uint64_t>(ordinal_controls) + 4095u) & ~uint64_t{4095u};
    size_t reader_chunk_bytes = 0;
    if (source_fusion != nullptr || (destination_fold != nullptr && !rewrite_cohort)) {
        const size_t ordinary_inputs = source_fusion != nullptr
            ? source_fusion->unfused_disk_input_count
            : destination_fold->upstream_disk_input_count;
        reader_chunk_bytes = UpperCompactionFusionReadChunkBytes(
            ordinary_inputs, disk_input_count,
            SortedRunReader::ResidentBufferBytes(false));
        if (reader_chunk_bytes == 0)
            throw std::length_error("unfused workspace cannot fund aligned fused readers");
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << (destination_fold != nullptr
                              ? "[tiering] destination-fold-memory out="
                              : "[tiering] upper-fusion-memory out=") << output_bucket_id
                      << " ordinary-inputs=" << ordinary_inputs
                      << " fused-inputs=" << disk_input_count
                      << " ranges=" << desired_partitions
                      << " reader-chunk-bytes=" << reader_chunk_bytes
                      << " route-limit=" << route_epoch_memory_limit_bytes << '\n';
        });
    }
    if (external_route_candidate && shared_memory_budget != nullptr &&
        shared_memory_budget->GetSnapshot().total_bytes >
            shared_memory_budget->GetSnapshot().memtable_limit_bytes) {
        // Partition count is also resident-memory concurrency: every active
        // range owns one writer ring plus one reader cursor per disk input.
        // Constrain the plan before splitters are selected so even deliberately
        // small database configurations can honor the resident pipeline cap
        // rather than discovering after planning that their fold cannot be admitted.
        const auto budget = shared_memory_budget->GetSnapshot();
        // This is dedicated, non-borrowable fold headroom. Planning against
        // it guarantees admission can wait only for an older fold, never for
        // memtables whose retirement may depend on this compaction.
        const uint64_t workspace_capacity =
            budget.total_bytes - budget.memtable_limit_bytes;
        auto bytes_per_range = [&](bool prefetch) -> uint64_t {
            const uint64_t reader_bytes = CompactionReaderResidentBytes(
                disk_input_count, prefetch, reader_chunk_bytes);
            if (reader_bytes > UINT64_MAX -
                    kCompactionWriteBytesPerRange) {
                throw std::overflow_error(
                    "compaction workspace per range overflows");
            }
            return reader_bytes + kCompactionWriteBytesPerRange;
        };
        auto memory_limited_ranges = [&](bool prefetch) -> size_t {
            if (route_epoch_memory_limit_bytes >= workspace_capacity)
                return 0;
            const uint64_t per_range = bytes_per_range(prefetch);
            return per_range == 0 ? 0 : static_cast<size_t>(
                (workspace_capacity - route_epoch_memory_limit_bytes) /
                per_range);
        };
        size_t memory_limited_partitions =
            memory_limited_ranges(reader_prefetch);
        const bool planned_prefetch = reader_prefetch;
        if (memory_limited_partitions == 0 && reader_prefetch) {
            // A spare chunk is a throughput optimization, not a correctness
            // requirement. Drop it before rejecting a valid small-cap fold.
            reader_prefetch = false;
            memory_limited_partitions = memory_limited_ranges(false);
        }
        if (memory_limited_partitions == 0) {
            throw std::length_error(
                "shared pipeline budget cannot fund one compaction range");
        }
        const size_t unconstrained_partitions = desired_partitions;
        // Queued ordinals own no readers/writers. Keep overdecomposition when
        // the gate funds the whole executor; otherwise retain the old small-P
        // fallback so this job can never exceed its reserved active bodies.
        if (memory_limited_partitions < aggregate_range_workers)
            desired_partitions = std::min(
                desired_partitions, std::max<size_t>(1, memory_limited_partitions));
        if (desired_partitions != unconstrained_partitions ||
            reader_prefetch != planned_prefetch) {
            const uint64_t per_range = bytes_per_range(reader_prefetch);
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] compaction-memory-plan out="
                          << output_bucket_id
                          << " requested-ranges=" << unconstrained_partitions
                          << " admitted-ranges=" << desired_partitions
                          << " reader-prefetch=" << (reader_prefetch ? 1 : 0)
                          << " reader-bytes-per-range="
                          << per_range - kCompactionWriteBytesPerRange
                          << " writer-bytes-per-range="
                          << kCompactionWriteBytesPerRange
                          << " route-bytes=" << route_epoch_memory_limit_bytes
                          << " workspace-capacity=" << workspace_capacity
                          << std::endl;
            });
        }
    }
    if (route_epoch_transfer) {
        // Physical route writers are shared by cohort/domain rather than owned
        // by a range, but every range still needs its fixed staging population.
        // Producer and consumer phases are disjoint, so the range-count
        // fallback is sized from the complete shared gate.
        const size_t direct_producer_limit = static_cast<size_t>(
            route_epoch_memory_limit_bytes /
            kRouteScratchDirectAlignment);
        if (direct_producer_limit == 0) {
            throw std::length_error(
                "route transient budget cannot fund direct scratch I/O");
        }
        desired_partitions = std::min(
            desired_partitions, direct_producer_limit);
    }
    if (streaming_route_transfer) {
        // All producer requirement words must stay inside one existing64KiB
        // journal block. The128-ordinal work cap is well below this limit;
        // retain the representation check for unusually large worker configs.
        if (exact_route_record_bytes >= detail::StreamingRouteJournal::kBlockBytes -
                sizeof(detail::StreamingRouteJournal::Header))
            throw std::length_error("streaming provenance cannot fit a journal block");
        const size_t header_limit =
            (detail::StreamingRouteJournal::kBlockBytes -
             sizeof(detail::StreamingRouteJournal::Header) - exact_route_record_bytes) /
            sizeof(uint64_t);
        desired_partitions = std::min(desired_partitions, header_limit);
        while (desired_partitions > 1 && StreamingRouteFixedBytes(
                desired_partitions,
                std::min(desired_partitions, aggregate_range_workers), 1,
                stream_ordinal_extra_bytes) > route_epoch_memory_limit_bytes / 3u)
            --desired_partitions;
    }
    if (desired_partitions > 1) {
        struct WeightedKey {
            std::vector<uint8_t> key;
            uint64_t weight = 0;
        };
        std::vector<WeightedKey> candidates;

        // Return a persisted page-fence key at a rank in this run's physical
        // page stream. Internal chunk separators describe every page after the
        // first; inter-chunk separators describe each chunk's first page.
        // Selecting only D interval boundaries per input keeps planning O(K*D)
        // decompressions regardless of database size while preserving each
        // input's key distribution and weighting it by its physical size.
        auto fence_at_rank = [](const BucketMetadata& meta,
                                uint64_t rank) -> std::vector<uint8_t> {
            std::vector<uint8_t> result;
            uint64_t consumed = 0;
            for (size_t ci = 0; ci < meta.chunks.size(); ++ci) {
                const ChunkEntry& chunk = meta.chunks[ci];
                const uint64_t span = chunk.end_page_index > chunk.start_page_index
                    ? chunk.end_page_index - chunk.start_page_index : 0;
                if (span == 0) continue;
                if (rank >= consumed + span) {
                    consumed += span;
                    continue;
                }
                const uint64_t offset = rank - consumed;
                if (offset == 0 && ci > 0 &&
                    ci - 1 < meta.chunk_separators.size()) {
                    const auto& separator = meta.chunk_separators[ci - 1];
                    return {separator.begin(), separator.end()};
                }
                const auto page_separators = meta.dump_chunk_separators(ci);
                if (page_separators.empty()) return result;
                const size_t index = static_cast<size_t>(std::min<uint64_t>(
                    offset == 0 ? 0 : offset - 1,
                    page_separators.size() - 1));
                return page_separators[index];
            }
            return result;
        };

        for (const auto& meta_ptr : input_metadata) {
            const BucketMetadata& meta = *meta_ptr;
            uint64_t pages = 0;
            for (const ChunkEntry& chunk : meta.chunks) {
                if (chunk.end_page_index > chunk.start_page_index)
                    pages += chunk.end_page_index - chunk.start_page_index;
            }
            if (pages < 2) continue;
            const uint64_t interval_base =
                pages / static_cast<uint64_t>(desired_partitions);
            const uint64_t interval_remainder =
                pages % static_cast<uint64_t>(desired_partitions);
            uint64_t previous_upper = 0;
            for (size_t sample = 0; sample < desired_partitions; ++sample) {
                // A candidate represents the mass interval ending at this
                // boundary. Midpoint samples treated as point masses choose
                // 1/8, 3/8, 5/8 for four equal workers, yielding the observed
                // 1:2:2:3 split. Upper boundaries make the common overlapping
                // case land at true 1/4, 1/2, 3/4 quantiles. Distribute the
                // remainder into the leading intervals so each boundary is at
                // most one physical page away from its exact quantile.
                const uint64_t intervals = static_cast<uint64_t>(sample + 1);
                const uint64_t upper = interval_base * intervals +
                    std::min<uint64_t>(interval_remainder, intervals);
                const uint64_t weight = upper - previous_upper;
                previous_upper = upper;
                if (weight == 0) continue;
                const uint64_t rank = std::min<uint64_t>(
                    pages - 1, upper);
                std::vector<uint8_t> key = fence_at_rank(meta, rank);
                if (!key.empty()) candidates.push_back({std::move(key), weight});
            }
        }

        // Fused immutable snapshots have no disk fence image. Sample the same
        // interval boundaries and weight each by the represented record count;
        // this is the in-memory analogue of physical-page weighting above.
        for (const auto& set : memory_snapshots) {
            for (const MemtableSnapshot& snapshot : set) {
                if (snapshot.size() < 2) continue;
                const uint64_t records = static_cast<uint64_t>(snapshot.size());
                const uint64_t interval_base =
                    records / static_cast<uint64_t>(desired_partitions);
                const uint64_t interval_remainder =
                    records % static_cast<uint64_t>(desired_partitions);
                uint64_t previous_upper = 0;
                for (size_t sample = 0; sample < desired_partitions; ++sample) {
                    const uint64_t intervals = static_cast<uint64_t>(sample + 1);
                    const uint64_t upper = interval_base * intervals +
                        std::min<uint64_t>(interval_remainder, intervals);
                    const uint64_t weight = upper - previous_upper;
                    previous_upper = upper;
                    if (weight == 0) continue;
                    const size_t index = std::min<size_t>(
                        snapshot.size() - 1, static_cast<size_t>(upper));
                    const MemSpan key = snapshot[index].key();
                    if (key.len != 0)
                        candidates.push_back({
                            std::vector<uint8_t>(key.data, key.data + key.len),
                            weight});
                }
            }
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const WeightedKey& a, const WeightedKey& b) {
                      return a.key < b.key;
                  });
        uint64_t total_weight = 0;
        for (const auto& candidate : candidates) {
            total_weight = candidate.weight > UINT64_MAX - total_weight
                ? UINT64_MAX : total_weight + candidate.weight;
        }
        size_t cursor = 0;
        uint64_t cumulative = 0;
        for (size_t j = 1; j < desired_partitions && total_weight != 0; ++j) {
            const uint64_t target = static_cast<uint64_t>(
                static_cast<long double>(total_weight) * j /
                desired_partitions);
            while (cursor < candidates.size() && cumulative < target) {
                cumulative = candidates[cursor].weight > UINT64_MAX - cumulative
                    ? UINT64_MAX : cumulative + candidates[cursor].weight;
                ++cursor;
            }
            if (cursor == 0) continue;
            const auto& key = candidates[cursor - 1].key;
            if (!key.empty() && (splitters.empty() || splitters.back() < key))
                splitters.push_back(key);
        }
        P_eff = static_cast<int>(splitters.size()) + 1;
    }
    if (streaming_route_transfer) {
        // Persisted splitter key payloads are ordinal-sized too. Include their
        // actual capacities, then coarsen boundaries (never key coverage) if
        // an unusual long-key shape cannot fund the initial decomposition.
        uint64_t splitter_bytes = splitters.capacity() * sizeof(splitters[0]);
        for (const auto& key : splitters) {
            if (key.capacity() > UINT64_MAX - splitter_bytes)
                throw std::length_error("range splitter storage overflow");
            splitter_bytes += key.capacity();
        }
        const uint64_t base_extra = stream_ordinal_extra_bytes;
        for (;;) {
            const uint64_t splitter_per_ordinal =
                splitter_bytes / static_cast<uint64_t>(P_eff) +
                static_cast<uint64_t>(splitter_bytes % static_cast<uint64_t>(P_eff) != 0);
            if (base_extra > UINT64_MAX - splitter_per_ordinal)
                throw std::length_error("range control reservation overflow");
            stream_ordinal_extra_bytes = base_extra + splitter_per_ordinal;
            if (P_eff == 1 || StreamingRouteFixedBytes(
                    static_cast<size_t>(P_eff),
                    std::min(static_cast<size_t>(P_eff), aggregate_range_workers), 1,
                    stream_ordinal_extra_bytes) <= route_epoch_memory_limit_bytes / 3u)
                break;
            // Keep a prefix of the splitters and widen the final interval.
            // This is rare admission fallback, not a scheduling heuristic.
            splitters.pop_back();
            --P_eff;
        }
    }

    // SST first keys are only an I/O subset optimization, never partition
    // authority. If one is unreadable, that input safely scans from its first
    // SST and the lower bound discards the prefix; the cooperative plan itself
    // remains valid because its splitters came from persisted fence metadata.
    if (P_eff > 1 && disk_input_count > 0) {
        input_first_keys.resize(disk_input_count);
        for (size_t i = 0; i < disk_input_count; ++i) {
            const auto& paths = input_runs[i].sst_paths;
            input_first_keys[i].resize(paths.size());
            for (size_t s = 1; s < paths.size(); ++s) {
                input_first_keys[i][s] = SstableFirstKey(paths[s], input_runs[i].record_format, input_runs[i].page_format);
                if (input_first_keys[i][s].empty()) {
                    input_first_keys[i].clear();
                    break;
                }
            }
        }
    }
    MemtableBudgetController::WorkspaceReservation
        compaction_workspace_reservation;
    struct TerminalWorkspaceGuard {
        IoRetryContext* owner;
        MemtableBudgetController::WorkspaceReservation& reservation;
        const std::function<void(MemtableBudgetController::WorkspaceReservation&&)>& retain;
        ~TerminalWorkspaceGuard() {
            if (owner != nullptr && owner->terminal_routing_stop() && reservation) {
                if (!retain) std::abort();
                retain(std::move(reservation));
            }
        }
    } terminal_workspace_guard{current_io_retry_context,
                              compaction_workspace_reservation, retain_terminal_workspace};
    uint64_t compaction_reader_reservation_bytes = 0;
    uint64_t compaction_writer_reservation_bytes = 0;
    uint64_t compaction_route_reservation_bytes = 0;
    uint64_t compaction_workspace_reservation_bytes = 0;
    if (shared_memory_budget != nullptr && external_route_candidate) {
        const uint64_t active_ranges = static_cast<uint64_t>(
            compaction_executor != nullptr
                ? std::min<size_t>(static_cast<size_t>(P_eff),
                                   compaction_executor->thread_count())
                : static_cast<size_t>(P_eff));
        auto checked_product = [](uint64_t a, uint64_t b,
                                  const char* what) -> uint64_t {
            if (a != 0 && b > UINT64_MAX / a)
                throw std::overflow_error(what);
            return a * b;
        };
        compaction_reader_reservation_bytes = checked_product(
            active_ranges, CompactionReaderResidentBytes(
                disk_input_count, reader_prefetch, reader_chunk_bytes),
            "compaction reader workspace overflows");
        compaction_writer_reservation_bytes = checked_product(
            active_ranges,
            static_cast<uint64_t>(kCompactionWriteBytesPerRange),
            "compaction writer workspace overflows");
        compaction_route_reservation_bytes =
            route_epoch_memory_limit_bytes;
        if (compaction_reader_reservation_bytes >
                UINT64_MAX - compaction_writer_reservation_bytes ||
            compaction_reader_reservation_bytes +
                    compaction_writer_reservation_bytes >
                UINT64_MAX - compaction_route_reservation_bytes) {
            throw std::overflow_error("compaction workspace overflows");
        }
        compaction_workspace_reservation_bytes =
            compaction_reader_reservation_bytes +
            compaction_writer_reservation_bytes +
            compaction_route_reservation_bytes;
        if (compaction_workspace_reservation_bytes > SIZE_MAX)
            throw std::overflow_error("compaction workspace exceeds size_t");
        const auto before = shared_memory_budget->GetSnapshot();
        const auto admission_begin = std::chrono::steady_clock::now();
        compaction_workspace_reservation =
            shared_memory_budget->ReserveWorkspace(
                static_cast<size_t>(compaction_workspace_reservation_bytes),
                should_cancel);
        const uint64_t admission_wait_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - admission_begin).count());
        if (!compaction_workspace_reservation) {
            if (current_io_retry_context != nullptr)
                current_io_retry_context->ThrowIfCompactionStopped();
            error = std::make_error_code(std::errc::operation_canceled);
            return std::nullopt;
        }
        const auto after = shared_memory_budget->GetSnapshot();
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] compaction-memory-admission out="
                      << output_bucket_id
                      << " requested="
                      << compaction_workspace_reservation.bytes()
                      << " mode=dedicated-workspace"
                      << " reader=" << compaction_reader_reservation_bytes
                      << " writer=" << compaction_writer_reservation_bytes
                      << " route=" << compaction_route_reservation_bytes
                      << " memtable-reserved-before=" << before.reserved_bytes
                      << " memtable-reserved-after=" << after.reserved_bytes
                      << " workspace-reserved-after="
                      << after.workspace_reserved_bytes
                      << " waited=" << admission_wait_ns / 1e9 << "s"
                      << std::endl;
        });
    }
    axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
        log << "[tiering] cooperative-plan out=" << output_bucket_id
                  << " tasks=" << P_eff
                  << " workers=" << (compaction_executor != nullptr
                                          ? compaction_executor->thread_count()
                                          : static_cast<size_t>(P_eff))
                  << " weighted-boundaries=" << splitters.size()
                  << " active-ranges="
                  << std::min(static_cast<size_t>(P_eff), aggregate_range_workers)
                  << " input-work-bytes=" << range_input_bytes
                  << " reader-prefetch="
                  << (reader_prefetch
                          ? (cooperative_read_pipeline != nullptr
                                 ? "uring-shared" : "legacy")
                          : "off")
                  << " async-depth="
                  << (cooperative_read_pipeline != nullptr
                          ? cooperative_read_pipeline->GetStats().capacity : 0)
                  << std::endl;
    });

    // Id blocks: partition p writes sstable ids from p*id_block. Output
    // Dedup shrinks the record count, but typed headers can expand a legacy
    // record or a smaller sequence delta. Five times the input SST count
    // bounds that expansion even for the smallest legacy record. This reserves
    // ids only, not storage or routing capacity.
    uint64_t id_block = 4;
    for (size_t i = 0; i < disk_input_count; ++i)
        id_block += input_runs[i].sst_paths.size() *
            (output_record_format == kTypedRecordFormat ? 5u : 1u);
    // Memory inputs add output pages without adding source SSTs. Bound their
    // partition id space from their uncompressed on-disk byte estimate, with
    // one extra SST per generation for packing/partition boundaries.
    id_block += memory_estimated_bytes / (64ull << 20) +
                (memory_inputs != nullptr ? memory_inputs->size() : 0) + 4;
    if (compaction_filters || (merges && merge_operators)) {
        // Callback output size need not be bounded by input size. Partition
        // the existing 64-bit file/page namespace, not physical capacity, into
        // disjoint ordered ranges. Published metadata rebases pages to dense
        // SST ordinals; caches, witnesses and file leases use full-width IDs.
        // No buffers, pages, routing entries or disk space are reserved here.
        // Leave two SSTs of arithmetic headroom for an end-page continuation.
        id_block = static_cast<uint64_t>(INT64_MAX) /
            BucketMetadata::PAGES_PER_SSTABLE / static_cast<uint64_t>(P_eff) - 2;
    }
    if (id_block == 0 || static_cast<uint64_t>(P_eff) >
            UINT64_MAX / id_block / BucketMetadata::PAGES_PER_SSTABLE) {
        throw std::length_error("partition SST/page namespace overflows");
    }

    auto unlink_output_sstable = [&](uint64_t sid) {
        UnlinkSstAndTrl(SstablePath(data_directory, output_bucket_id, sid, output_file_number));
    };

    // EAGER SUPERSESSION shared state: one snapshot slot per partition, output
    // identity for the metadata the seal sites publish. Inert unless the flag,
    // the callback, and an active flip are all present.
    SealShared seal_shared;
    // The seal frontier is the route-transfer mechanism for every merge:
    // publish sealed output pages, insert their routes, then remove precisely
    // the contributing input values. This is safe across levels and when the
    // growing bottom is rewritten within one level.
    // Whole-level transfers have their own exact commit protocol: every
    // destination route is inserted while the complete source level remains
    // authoritative, then the final output is published and the source slot
    // is reset once.  Eager sealing is a different ownership protocol which
    // publishes partial outputs and retires source routes by frontier.  Mixing
    // the two lets the eager path remove a source route before the exact path's
    // complete-output commit (observed as a sole partial-output candidate with
    // no fence page).  They are therefore mutually exclusive.
    const bool seal_active = !whole_run_deletion && !upper_route_transfer && !bottom_route_transfer &&
                             consumed_level_idx >= 0 &&
                             on_seal_publish != nullptr && trl_map != nullptr &&
                             !flip_inputs.empty();
    BottomEpochRouteTransfer bottom_epoch_transfer;
    BottomEpochRouteTransfer* bottom_epoch_transfer_ptr = nullptr;
    if (route_epoch_transfer) {
        bottom_epoch_transfer.map = trl_map;
        bottom_epoch_transfer.pipeline = compaction_executor->route_pipeline();
        bottom_epoch_transfer.batch =
            bottom_epoch_transfer.pipeline->CreateBatch();
        bottom_epoch_transfer.input_values = flip_inputs;
        bottom_epoch_transfer.has_discard_bit = may_discard;
        bottom_epoch_transfer.mask_bytes = (flip_inputs.size() + static_cast<size_t>(may_discard) + 7u) / 8u;
        if (bottom_epoch_transfer.mask_bytes == 0 ||
            bottom_epoch_transfer.mask_bytes >
                UINT16_MAX - sizeof(uint64_t)) {
            throw std::length_error("route provenance mask is too wide");
        }
        bottom_epoch_transfer.output_value = route_output_num;
        bottom_epoch_transfer.refresh_stable_routes = refresh_resident_routes;
        bottom_epoch_transfer.deferred_source_level = consumed_level_idx;
        bottom_epoch_transfer.involved_entries =
            route_transient_budget.involved_entries;
        bottom_epoch_transfer.population_budget_bytes =
            route_transient_budget.bytes;
        bottom_epoch_transfer.memory_limit_bytes =
            route_epoch_memory_limit_bytes;
        bottom_epoch_transfer.producer_partition_count =
            static_cast<size_t>(P_eff);
        if (bottom_epoch_transfer.producer_partition_count == 0)
            std::abort();
        // A destination domain cannot retire until every producer is closed.
        // This is one correctness epoch, not a population-tuned cohort count.
        const size_t route_cohort_count = 1;
        bottom_epoch_transfer.producer_cohorts.resize(
            bottom_epoch_transfer.producer_partition_count);
        bottom_epoch_transfer.cohorts.resize(route_cohort_count);
        for (size_t partition = 0;
             partition < bottom_epoch_transfer.producer_partition_count;
             ++partition) {
            const size_t cohort = std::min(
                route_cohort_count - 1,
                partition * route_cohort_count /
                    bottom_epoch_transfer.producer_partition_count);
            bottom_epoch_transfer.producer_cohorts[partition] = cohort;
            ++bottom_epoch_transfer.cohorts[cohort].expected_producers;
        }
        const bool stable_reuse = bottom_epoch_transfer.has_discard_bit || std::find(
            bottom_epoch_transfer.input_values.begin(),
            bottom_epoch_transfer.input_values.end(),
            bottom_epoch_transfer.output_value) !=
            bottom_epoch_transfer.input_values.end();
        ExternalRouteDomainPlan domain_plan;
        {
            auto width_freeze = trl_map->AcquireSweepWidthFreeze();
            const auto route_layout = trl_map->GetLevelLayout();
            auto level_for_value = [&](uint16_t value) {
                return std::find_if(
                    route_layout.begin(), route_layout.end(),
                    [value](const TRLMap::LevelLayout& level) {
                        return value >= level.cfg.valueMin &&
                            value <= level.cfg.valueMax;
                    });
            };
            const auto destination = std::find_if(
                route_layout.begin(), route_layout.end(),
                [route_output_num](const TRLMap::LevelLayout& level) {
                    return route_output_num >= level.cfg.valueMin &&
                        route_output_num <= level.cfg.valueMax;
                });
            const auto source = std::find_if(
                route_layout.begin(), route_layout.end(),
                [consumed_level_idx](const TRLMap::LevelLayout& level) {
                    return consumed_level_idx >= 0 &&
                        level.levelIdx ==
                            static_cast<uint32_t>(consumed_level_idx);
                });
            if (destination == route_layout.end() ||
                source == route_layout.end() ||
                destination->levelIdx == source->levelIdx ||
                destination->bitsPerEntry == 0 ||
                destination->cfg.bitSpacePower < kTrlSlotsPerChunkLog2 ||
                source->cfg.bitSpacePower < kTrlSlotsPerChunkLog2) {
                throw std::logic_error(
                    "route epoch cannot form independent chunk domains");
            }
            const uint64_t expected_destination_chunks = uint64_t{1} <<
                (destination->cfg.bitSpacePower -
                 kTrlSlotsPerChunkLog2);
            const uint64_t expected_source_chunks = uint64_t{1} <<
                (source->cfg.bitSpacePower - kTrlSlotsPerChunkLog2);
            if (destination->chunkCount != expected_destination_chunks ||
                source->chunkCount != expected_source_chunks) {
                throw std::logic_error(
                    "route epoch chunk geometry is not integral");
            }
            std::vector<uint16_t> mutation_values;
            mutation_values.push_back(route_output_num);
            for (uint16_t value : flip_inputs) {
                const auto level = level_for_value(value);
                if (level == route_layout.end()) {
                    throw std::logic_error(
                        "route epoch input is outside the TRL layout");
                }
                if (level->levelIdx != source->levelIdx) {
                    bottom_epoch_transfer.mutation_input_values.push_back(
                        value);
                    mutation_values.push_back(value);
                }
            }
            // GetLevelLayout describes the lazy successor, but memory
            // admission also charges the still-authoritative old parents.
            // Do not split a parent between independently admitted domains.
            const unsigned mutation_chunk_prefix_bits =
                trl_map->MinChunkPrefixBitsWidthFrozen(mutation_values, true);
            bottom_epoch_transfer.mutation_chunk_prefix_bits =
                mutation_chunk_prefix_bits;
            if (const char* value = std::getenv("AXIOM_ROUTE_INNER_PARALLEL"))
                bottom_epoch_transfer.inner_parallel_enabled =
                    std::strcmp(value, "1") == 0;
            const unsigned source_chunk_prefix_bits =
                source->cfg.bitSpacePower - kTrlSlotsPerChunkLog2;
            bottom_epoch_transfer.destination_bits_per_entry =
                destination->bitsPerEntry;
            domain_plan = PlanExternalRouteDomains(
                bottom_epoch_transfer.involved_entries,
                bottom_epoch_transfer.memory_limit_bytes,
                bottom_epoch_transfer.mask_bytes,
                stable_reuse,
                bottom_epoch_transfer.destination_bits_per_entry,
                destination->chunkCount,
                mutation_chunk_prefix_bits,
                source_chunk_prefix_bits,
                bottom_epoch_transfer.pipeline->worker_count(),
                bottom_epoch_transfer.producer_partition_count);
            bottom_epoch_transfer.domain_bits = domain_plan.domain_bits;
            bottom_epoch_transfer.retirement_domain_bits =
                domain_plan.retirement_domain_bits;
            bottom_epoch_transfer.destination_chunks_per_domain =
                destination->chunkCount >> domain_plan.domain_bits;
            if (bottom_epoch_transfer.destination_chunks_per_domain == 0)
                std::abort();
        }
        bottom_epoch_transfer.producer_block_records =
            domain_plan.producer_block_records;
        bottom_epoch_transfer.direct_block_bytes =
            domain_plan.direct_block_bytes;
        bottom_epoch_transfer.direct_read_bytes =
            domain_plan.direct_block_bytes;
        bottom_epoch_transfer.producer_staging_bytes_per_partition =
            domain_plan.producer_staging_bytes_per_partition;
        bottom_epoch_transfer.producer_staging_reserved_bytes =
            domain_plan.producer_staging_reserved_bytes;
        bottom_epoch_transfer.scheduler_metadata_bytes =
            domain_plan.scheduler_metadata_bytes;
        bottom_epoch_transfer.producer_write_task_limit =
            bottom_epoch_transfer.pipeline->worker_count();
        if (bottom_epoch_transfer.producer_write_task_limit == 0)
            std::abort();
        bottom_epoch_transfer.route_domain_count = domain_plan.domain_count;
        bottom_epoch_transfer.retirement_domain_count =
            domain_plan.retirement_domain_count;
        if (bottom_epoch_transfer.retirement_domain_count == 0 ||
            bottom_epoch_transfer.route_domain_count %
                    bottom_epoch_transfer.retirement_domain_count != 0) {
            std::abort();
        }
        bottom_epoch_transfer.route_domains_per_retirement_domain =
            bottom_epoch_transfer.route_domain_count /
            bottom_epoch_transfer.retirement_domain_count;
        bottom_epoch_transfer.extent_index_bytes =
            domain_plan.extent_index_bytes;
        bottom_epoch_transfer.extent_capacity = domain_plan.extent_capacity;
        bottom_epoch_transfer.extent_index.Reset(
            bottom_epoch_transfer.extent_index_bytes);
        bottom_epoch_transfer.extents =
            reinterpret_cast<BottomEpochRouteExtent*>(
                bottom_epoch_transfer.extent_index.data());

        // One scheduler owner per complete chunk-aligned hash prefix. Physical
        // I/O is independent: every domain writes extents into one cohort file.
        bottom_epoch_transfer.domains.Reset(
            bottom_epoch_transfer.route_domain_count,
            "axiom-route-domains");
        bottom_epoch_transfer.retirement_domains.Reset(
            bottom_epoch_transfer.retirement_domain_count,
            "axiom-route-retire-domains");
        bottom_epoch_transfer.activity_target = domain_plan.projected_lanes;
        for (auto& cohort : bottom_epoch_transfer.cohorts) {
            if (cohort.expected_producers == 0) std::abort();
            cohort.writer_count = bottom_epoch_transfer.route_domain_count;
            cohort.writers.Reset(
                cohort.writer_count, "axiom-route-writers");
        }
        uint64_t mapped_scheduler_bytes =
            bottom_epoch_transfer.domains.mapped_bytes();
        if (bottom_epoch_transfer.retirement_domains.mapped_bytes() >
                UINT64_MAX - mapped_scheduler_bytes) {
            std::abort();
        }
        mapped_scheduler_bytes +=
            bottom_epoch_transfer.retirement_domains.mapped_bytes();
        for (const auto& cohort : bottom_epoch_transfer.cohorts) {
            if (cohort.writers.mapped_bytes() >
                    UINT64_MAX - mapped_scheduler_bytes) {
                std::abort();
            }
            mapped_scheduler_bytes += cohort.writers.mapped_bytes();
        }
        if (mapped_scheduler_bytes >
            bottom_epoch_transfer.scheduler_metadata_bytes) {
            std::abort();
        }
        {
            std::lock_guard<std::mutex> lock(
                bottom_epoch_transfer.domain_mutex);
            SampleBottomEpochActivityLocked(bottom_epoch_transfer);
        }
        const uint64_t bytes_per_domain =
            bottom_epoch_transfer.direct_block_bytes;
        if (bottom_epoch_transfer.route_domain_count >
            UINT64_MAX / bytes_per_domain)
            std::abort();
        bottom_epoch_transfer.producer_buffer_bytes_per_cohort =
            bottom_epoch_transfer.route_domain_count * bytes_per_domain;
        if (bottom_epoch_transfer.producer_buffer_bytes_per_cohort >
            bottom_epoch_transfer.memory_limit_bytes)
            std::abort();
        if (route_cohort_count >
            UINT64_MAX /
                bottom_epoch_transfer.producer_buffer_bytes_per_cohort)
            std::abort();
        const uint64_t writer_reservation_bytes =
            route_cohort_count *
            bottom_epoch_transfer.producer_buffer_bytes_per_cohort;
        if (writer_reservation_bytes > UINT64_MAX -
                bottom_epoch_transfer.producer_staging_reserved_bytes ||
            writer_reservation_bytes +
                    bottom_epoch_transfer.producer_staging_reserved_bytes >
                UINT64_MAX - bottom_epoch_transfer.extent_index_bytes ||
            writer_reservation_bytes +
                    bottom_epoch_transfer.producer_staging_reserved_bytes +
                    bottom_epoch_transfer.extent_index_bytes >
                UINT64_MAX -
                    bottom_epoch_transfer.scheduler_metadata_bytes)
            std::abort();
        const uint64_t producer_reservation_bytes =
            writer_reservation_bytes +
            bottom_epoch_transfer.producer_staging_reserved_bytes +
            bottom_epoch_transfer.extent_index_bytes +
            bottom_epoch_transfer.scheduler_metadata_bytes;
        const uint64_t producer_budget =
            bottom_epoch_transfer.memory_limit_bytes;
        if (producer_reservation_bytes > producer_budget)
            std::abort();
        for (size_t cohort_index = 0;
             cohort_index < bottom_epoch_transfer.cohorts.size();
             ++cohort_index) {
            auto& cohort = bottom_epoch_transfer.cohorts[cohort_index];
            if (cohort.expected_producers >
                (UINT64_MAX -
                    bottom_epoch_transfer.producer_buffer_bytes_per_cohort) /
                    bottom_epoch_transfer
                        .producer_staging_bytes_per_partition) {
                std::abort();
            }
            cohort.producer_buffer_bytes =
                bottom_epoch_transfer.producer_buffer_bytes_per_cohort +
                cohort.expected_producers *
                    bottom_epoch_transfer.producer_staging_bytes_per_partition;
            cohort.scratch =
                std::make_unique<BottomEpochRouteScratchFile>();
            std::ostringstream path;
            path << data_directory << "/" << output_bucket_id
                 << "-bottom-epoch-c" << cohort_index << ".route";
            cohort.scratch->path = path.str();
            const auto create_begin = std::chrono::steady_clock::now();
            for (uint64_t attempt = 0;;) {
                cohort.scratch->fd = axiom::storage::open(
                    cohort.scratch->path.c_str(),
                    O_RDWR | O_CREAT | O_TRUNC | O_DIRECT | O_CLOEXEC,
                    0644);
                const int e = errno ? errno : EIO;
                if (cohort.scratch->fd >= 0) break;
                if (IoErrnoIsBug(e)) std::abort();
                IoRetryBackoff(
                    "bottom-epoch-route-create", e, ++attempt,
                    data_directory.c_str());
            }
            bottom_epoch_transfer.producer_create_ops.fetch_add(
                1, std::memory_order_relaxed);
            bottom_epoch_transfer.producer_create_ns.fetch_add(
                static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() -
                        create_begin).count()),
                std::memory_order_relaxed);
            for (size_t domain = 0;
                 domain < bottom_epoch_transfer.route_domain_count;
                 ++domain) {
                auto& writer = cohort.writers[domain];
                writer.scratch = cohort.scratch.get();
                writer.block.Reset(
                    bottom_epoch_transfer.direct_block_bytes);
            }
        }
        bottom_epoch_transfer.memory_live_bytes = producer_reservation_bytes;
        bottom_epoch_transfer.memory_peak_bytes = producer_reservation_bytes;
        bottom_epoch_transfer.pipeline->AccountRouteMemory(
            producer_reservation_bytes, 0, 0);
        bottom_epoch_transfer_ptr = &bottom_epoch_transfer;
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-epoch pipeline out="
                      << output_bucket_id
                      << " scope=" << (upper_route_transfer ? "upper" : "bottom")
                      << " source-routes=" << upper_source_routes
                      << " exact-journal-bytes=" << upper_route_journal_bytes
                      << " involved-entries="
                      << bottom_epoch_transfer.involved_entries
                      << " transient-bits-per-entry="
                      << kRouteTransientBitsPerEntry
                      << " population-budget="
                      << bottom_epoch_transfer.population_budget_bytes
                      << " inline-journal-limit="
                      << inline_journal_limit_bytes
                      << " data-ranges=" << P_eff
                      << " route-cohorts="
                      << bottom_epoch_transfer.cohorts.size()
                      << " hash-domains="
                      << bottom_epoch_transfer.route_domain_count
                      << " scheduler-domains="
                      << bottom_epoch_transfer.domains.size()
                      << " source-retirement-domains="
                      << bottom_epoch_transfer.retirement_domains.size()
                      << " mutation-domains-per-source-domain="
                      << bottom_epoch_transfer
                             .route_domains_per_retirement_domain
                      << " physical-scratch-files="
                      << bottom_epoch_transfer.cohorts.size()
                      << " projected-route-lanes="
                      << domain_plan.projected_lanes
                      << " destination-bits-per-entry="
                      << bottom_epoch_transfer.destination_bits_per_entry
                      << " destination-chunks-per-domain="
                      << bottom_epoch_transfer.destination_chunks_per_domain
                      << " route-workers="
                      << bottom_epoch_transfer.pipeline->worker_count()
                      << " producer-write-task-limit="
                      << bottom_epoch_transfer.producer_write_task_limit
                      << " memory-admission=pre-submit-domain"
                      << " route-parallelism=memory-adaptive"
                      << " producer-buffer-per-cohort="
                      << bottom_epoch_transfer.producer_buffer_bytes_per_cohort
                      << " producer-stage-records="
                      << kBottomEpochProducerStageRecords
                      << " producer-stage-bytes-per-partition="
                      << bottom_epoch_transfer.producer_staging_bytes_per_partition
                      << " producer-block-records="
                      << bottom_epoch_transfer.producer_block_records
                      << " producer-direct-block-bytes="
                      << bottom_epoch_transfer.direct_block_bytes
                      << " consumer-direct-read-bytes="
                      << bottom_epoch_transfer.direct_read_bytes
                      << " extent-index-bytes="
                      << bottom_epoch_transfer.extent_index_bytes
                      << " scheduler-metadata-bytes="
                      << bottom_epoch_transfer.scheduler_metadata_bytes
                      << " extent-capacity="
                      << bottom_epoch_transfer.extent_capacity
                      << " scratch-io=direct"
                      << " producer-reserved="
                      << producer_reservation_bytes
                      << " producer-budget=" << producer_budget
                      << " consumer-admission-bytes="
                      << (bottom_epoch_transfer.memory_limit_bytes -
                          bottom_epoch_transfer.extent_index_bytes -
                          bottom_epoch_transfer.scheduler_metadata_bytes)
                      << " memory-limit-source="
                      << (route_transient_budget.bytes >=
                                  kExternalRouteTransientMinimumBytes
                              ? "population-bit"
                              : "8MiB-fixed-floor")
                      << " memory-limit="
                      << bottom_epoch_transfer.memory_limit_bytes << std::endl;
        });
    }
    InlineRouteTransfer inline_transfer;
    StreamingRouteDomainPlan streaming_domain_plan;
    InlineRouteTransfer* inline_transfer_ptr = nullptr;
    if (inline_route_transfer) {
        // The transfer owns one transient bit per entry in the unique source
        // and destination TRL levels it actually mutates. At most half of the
        // variable allowance holds compact journal records; the other half
        // funds the relocation primitive's simultaneously live workspace.
        // Producer slices are sized from that same journal allowance.
        inline_transfer.output_bucket_id = output_bucket_id;
        inline_transfer.output_bucket_number = output_bucket_uint16;
        inline_transfer.output_value = route_output_num;
        inline_transfer.output_max_seq = max_seq;
        inline_transfer.output_file_number = output_file_number;
        inline_transfer.record_format = output_record_format;
        inline_transfer.record_base_seq = min_seq;
        inline_transfer.range_tombstones = range_coverage;
        inline_transfer.input_values = flip_inputs;
        inline_transfer.routed_inputs = routed_inputs;
        inline_transfer.publish = on_seal_publish;
        inline_transfer.map = trl_map;
        inline_transfer.has_discard_bit = may_discard;
        inline_transfer.mask_bytes = (flip_inputs.size() + static_cast<size_t>(inline_transfer.has_discard_bit) + 7) / 8;
        inline_transfer.stable_reuse_possible = inline_transfer.has_discard_bit || std::find(
            flip_inputs.begin(), flip_inputs.end(), route_output_num) !=
            flip_inputs.end();
        inline_transfer.refresh_stable_routes = refresh_resident_routes;
        inline_transfer.streaming = streaming_route_transfer;
        inline_transfer.deferred_source_level = streaming_route_transfer
            ? -1 : consumed_level_idx;
        inline_transfer.involved_entries =
            route_transient_budget.involved_entries;
        inline_transfer.transient_limit_bytes =
            streaming_route_transfer ? route_epoch_memory_limit_bytes
                                     : route_transient_budget.bytes;
        inline_transfer.working_fixed_reserve_bytes =
            inline_working_fixed_reserve_bytes;
        inline_transfer.journal_limit_bytes =
            inline_journal_limit_bytes;
        inline_transfer.route_pipeline = compaction_executor != nullptr
            ? compaction_executor->route_pipeline() : nullptr;
        if (inline_transfer.route_pipeline != nullptr)
            inline_transfer.route_batch =
                inline_transfer.route_pipeline->CreateBatch();
        unsigned scheduler_domain_bits = 0;
        if (inline_transfer.route_pipeline != nullptr) {
            const size_t workers = inline_transfer.route_pipeline->worker_count();
            const size_t desired_domains = workers > SIZE_MAX / 2
                ? SIZE_MAX : workers * 2;
            size_t domains = 1;
            while (domains < desired_domains &&
                   scheduler_domain_bits < sizeof(size_t) * 8 - 1) {
                domains <<= 1;
                ++scheduler_domain_bits;
            }
        }
        {
            std::vector<uint16_t> domain_values = flip_inputs;
            domain_values.push_back(route_output_num);
            auto width_freeze = trl_map->AcquireSweepWidthFreeze();
            inline_transfer.stream_mutation_prefix_bits =
                trl_map->MinChunkPrefixBitsWidthFrozen(
                    domain_values, streaming_route_transfer);
            inline_transfer.domain_bits = std::min<unsigned>(
                scheduler_domain_bits,
                inline_transfer.stream_mutation_prefix_bits);
            if (streaming_route_transfer) {
                inline_transfer.domain_bits = std::min(inline_transfer.domain_bits, 8u);
                const char* inner = std::getenv("AXIOM_ROUTE_INNER_PARALLEL");
                inline_transfer.stream_inner_parallel_enabled =
                    inner != nullptr && std::strcmp(inner, "1") == 0;
                const auto layout = trl_map->GetLevelLayout();
                for (const auto& level : layout) {
                    if (route_output_num >= level.cfg.valueMin &&
                        route_output_num <= level.cfg.valueMax) {
                        inline_transfer.stream_destination_bpe = level.bitsPerEntry;
                        inline_transfer.stream_destination_chunks =
                            level.chunkCount;
                    }
                }
                if (inline_transfer.stream_destination_bpe == 0 ||
                    inline_transfer.stream_destination_chunks == 0)
                    throw std::logic_error("streaming output geometry is absent");
                streaming_domain_plan = PlanStreamingRouteDomains(
                    inline_transfer.transient_limit_bytes,
                    static_cast<size_t>(P_eff),
                    std::min(static_cast<size_t>(P_eff), aggregate_range_workers),
                    stream_ordinal_extra_bytes, inline_transfer.mask_bytes,
                    inline_transfer.stable_reuse_possible,
                    inline_transfer.stream_destination_bpe,
                    inline_transfer.stream_destination_chunks,
                    inline_transfer.domain_bits,
                    inline_transfer.stream_mutation_prefix_bits,
                    inline_transfer.route_pipeline->worker_count(),
                    inline_transfer.stream_inner_parallel_enabled);
                if (streaming_domain_plan.domain_count == 0)
                    throw std::length_error("streaming gate cannot fund one mutation");
                inline_transfer.domain_bits = streaming_domain_plan.domain_bits;
                inline_transfer.stream_destination_chunks >>= inline_transfer.domain_bits;
            }
        }
        const size_t domain_count = size_t{1} << inline_transfer.domain_bits;
        inline_transfer.domains.resize(domain_count);
        const uint64_t route_record_bytes = sizeof(uint64_t) +
            static_cast<uint64_t>(inline_transfer.mask_bytes);
        const size_t producer_count =
            static_cast<size_t>(std::max(1, P_eff));
        if (streaming_route_transfer) {
            InitializeStreamingStorage(inline_transfer, producer_count,
                std::min(producer_count, aggregate_range_workers), stream_ordinal_extra_bytes,
                streaming_domain_plan, data_directory);
        } else {
            if (producer_count > UINT64_MAX / route_record_bytes ||
                inline_transfer.journal_limit_bytes / 2u <
                    producer_count * route_record_bytes) {
                throw std::length_error(
                    "route transient budget cannot fund producer slices");
            }
            inline_transfer.producer_slice_records =
                static_cast<size_t>(std::min<uint64_t>(
                    65536u,
                    (inline_transfer.journal_limit_bytes / 2u) /
                        (producer_count * route_record_bytes)));
            inline_transfer.task_target_bytes = std::max<uint64_t>(
                route_record_bytes,
                inline_transfer.journal_limit_bytes /
                    (2u * domain_count));
        }
        inline_transfer.parts.resize(
            producer_count);
        inline_transfer_ptr = &inline_transfer;
        if (PhaseTrace::Enabled()) {
            LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] in-band-route log " << output_bucket_id
                      << " publish-queue=" << inline_transfer.publication.mutex_address()
                      << " admission=" << &inline_transfer.route_mutex << '\n';
            });
        }
    }
    // Disk-only whole-level epochs can advance source frontiers behind their
    // durably published output ranges. Empty-bottom birth (zero physical
    // inputs) and an ordinary bottom fold (one) use that same protocol. Two
    // bottom fragments mean restart recovery: write the third generation
    // atomically and leave both recovery inputs intact until its exact terminal
    // transfer, preventing crash accumulation.
    const bool progressive_fragments = !whole_run_deletion && !inline_route_transfer &&
        on_fragment_commit != nullptr &&
        memory_record_count == 0 &&
        (!bottom_route_transfer || physical_bottom_inputs <= 1);
    if (seal_active || progressive_fragments) {
        seal_shared.output_bucket_id = output_bucket_id;
        seal_shared.output_bucket_number = output_bucket_uint16;
        seal_shared.record_format = output_record_format;
        seal_shared.record_base_seq = min_seq;
        seal_shared.range_tombstones = range_coverage;
        seal_shared.record_max_seq = max_seq;
        seal_shared.file_number = output_file_number;
        seal_shared.parts.resize(static_cast<size_t>(std::max(1, P_eff)));
    }

    std::vector<std::vector<size_t>> fragment_progress(
        static_cast<size_t>(std::max(1, P_eff)),
        std::vector<size_t>(input_runs.size(), 0));
    std::vector<char> fragment_part_complete(
        static_cast<size_t>(std::max(1, P_eff)), 0);
    std::vector<char> fragment_manifested(
        static_cast<size_t>(std::max(1, P_eff)), 0);
    std::vector<uint32_t> manifested_fragments;
    // Absolute count of source SSTs already removed from both the published
    // run and input_metadata.  Keeping the compaction-local metadata rebased
    // to this frontier lets committed prefix fence owners die immediately
    // instead of retaining a complete source image until CompactRuns returns.
    std::vector<size_t> fragment_retired(disk_input_count, 0);
    uint64_t fragment_image_writes = 0;
    uint64_t fragment_image_bytes = 0;
    uint64_t fragment_manifest_writes = 0;
    uint64_t fragment_manifest_bytes = 0;
    uint64_t former_flat_image_bytes = 0;
    bool output_registered_early = false;
    bool progressive_source_committed = false;
    std::function<void(BucketMetadata&&, size_t,
                       const std::vector<size_t>&, bool)>
        durable_seal_handler;
    if (progressive_fragments) {
        durable_seal_handler =
            [&](BucketMetadata&& snap, size_t part,
                const std::vector<size_t>& progress, bool part_complete) {
                // MergePartition calls this while holding seal_shared.mu, so
                // snapshots, partition progress, and source frontier commits
                // are globally ordered even when partitions seal concurrently.
                fragment_progress[part] = progress;
                fragment_part_complete[part] = part_complete ? 1 : 0;

                auto persist = [&](auto&& save, const char* what) {
                    for (uint64_t attempt = 0;;) {
                        std::error_code mec = save();
                        if (!mec) return;
                        if (IoErrnoIsBug(mec.value())) {
                            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                                log << "[compaction] FATAL bug-class " << what
                                          << " metadata errno=" << mec.value()
                                          << std::endl;
                            });
                            std::abort();
                        }
                        IoRetryBackoff(what, mec.value(), ++attempt,
                                       data_directory.c_str());
                    }
                };

                // Destination durability is the first half of the invariant.
                // The partition image is position-independent and replaces
                // only that partition's prior frontier.  The manifest names
                // it only after the image is durable; existing manifest
                // entries can observe a monotonic replacement directly.
                if (!seal_shared.parts[part].any) return;
                BucketMetadata fragment = BuildSealFragment(seal_shared, part);
                const std::optional<uint64_t> fragment_bytes =
                    fragment.runmeta_encoded_bytes();
                const std::optional<uint64_t> flat_bytes =
                    snap.runmeta_encoded_bytes();
                if (!fragment_bytes.has_value() || !flat_bytes.has_value()) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                        log << "[compaction] FATAL: fragment metadata size overflow"
                                  << std::endl;
                    });
                    FailIoTerminal(EOVERFLOW, "compaction-fragment-size");
                }
                persist(
                    [&] {
                        return fragment.save_runmeta_fragment_atomic(
                            data_directory, static_cast<uint32_t>(part));
                    },
                    "fragment-output-image");
                ++fragment_image_writes;
                fragment_image_bytes += *fragment_bytes;
                former_flat_image_bytes += *flat_bytes;
                if (!fragment_manifested[part]) {
                    std::vector<uint32_t> next = manifested_fragments;
                    next.insert(std::lower_bound(
                                    next.begin(), next.end(),
                                    static_cast<uint32_t>(part)),
                                static_cast<uint32_t>(part));
                    persist(
                        [&] {
                            return BucketMetadata::save_runmeta_manifest_atomic(
                                data_directory, output_bucket_id, next);
                        },
                        "fragment-output-manifest");
                    ++fragment_manifest_writes;
                    fragment_manifest_bytes +=
                        sizeof(uint64_t) * 2 + sizeof(uint32_t) * 2 +
                        next.size() * sizeof(uint32_t);
                    manifested_fragments = std::move(next);
                    fragment_manifested[part] = 1;
                }
                if (!output_registered_early) {
                    for (uint64_t attempt = 0;;) {
                        std::error_code rec;
                        if (bucket_id_allocator->RegisterCompactedRun(
                                output_id, min_seq, max_seq, rec,
                                /*complete=*/false, std::nullopt, output_file_number))
                            break;
                        if (rec && rec != std::errc::io_error) {
                            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                                log << "[tiering] FATAL: fragment registration rejected for "
                                          << output_bucket_id << ": " << rec.message()
                                          << std::endl;
                            });
                            FailIoTerminal(rec ? rec.value() : EIO, "compaction-fragment-registration");
                        }
                        IoRetryBackoff("fragment-register", rec ? rec.value() : EIO,
                                       ++attempt, data_directory.c_str());
                    }
                    output_registered_early = true;
                    release_guard.committed = true;
                }

                size_t leading_complete = 0;
                while (leading_complete < fragment_part_complete.size() &&
                       fragment_part_complete[leading_complete])
                    ++leading_complete;

                // Source retirement is a KEYSPACE decision, not a merge-cursor
                // decision.  A cursor can be ahead of the last closed output
                // chunk by almost one chunk: its current key has been consumed
                // by the merge loop, while that output chunk is still absent
                // from the published fence image.  Using the cursor's source
                // SST index here retired input bytes beyond the readable output
                // frontier (observed as a narrow band of transient bottom misses
                // at every durable seal).
                //
                // Only the leading contiguous partition prefix is eligible for
                // physical retirement.  Its last published key is the exact
                // durable boundary.  Project that key through EACH source's own
                // fences and retain the SST containing it; only complete SSTs
                // strictly before that page may disappear.  The cursor-derived
                // progress remains an upper bound/assertion aid, never the
                // authority.
                const std::vector<uint8_t>* durable_key_frontier = nullptr;
                size_t frontier_part = leading_complete;
                if (frontier_part < seal_shared.parts.size() &&
                    seal_shared.parts[frontier_part].any &&
                    !seal_shared.parts[frontier_part].last_key.empty()) {
                    durable_key_frontier =
                        &seal_shared.parts[frontier_part].last_key;
                } else if (frontier_part > 0 &&
                           seal_shared.parts[frontier_part - 1].any &&
                           !seal_shared.parts[frontier_part - 1].last_key.empty()) {
                    durable_key_frontier =
                        &seal_shared.parts[frontier_part - 1].last_key;
                    --frontier_part;
                }

                const size_t sealed_sstables = snap.sstable_ids.size();
                CompactionFragmentCommit commit;
                commit.output = std::move(snap);
                commit.retire_source_files =
                    !whole_source_level_retirement && source_fusion == nullptr;
                struct RetiredPrefix {
                    std::shared_ptr<PhysicalRunFiles> files;
                    std::vector<std::string> paths;
                };
                std::vector<RetiredPrefix> retired_sst_paths;
                struct MetadataAdvance {
                    size_t input_index;
                    size_t absolute_sst_frontier;
                    std::shared_ptr<const BucketMetadata> suffix;
                };
                std::vector<MetadataAdvance> metadata_advances;
                for (size_t i = 0; i < disk_input_count; ++i) {
                    // Whole-level route transfer keeps the complete ON-DISK
                    // source image as its crash-recovery witness. Its
                    // published in-memory view may still advance to the
                    // unread suffix: covered keys resolve to the durable
                    // output fragment through the range redirect, and a
                    // restart reconstructs from the untouched full image.
                    if (durable_key_frontier == nullptr) continue;
                    const size_t metadata_base = fragment_retired[i];
                    if (metadata_base > input_runs[i].sst_paths.size() ||
                        input_metadata[i]->sstable_ids.size() !=
                            input_runs[i].sst_paths.size() - metadata_base) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                            log << "[compaction] FATAL: progressive source "
                                         "metadata frontier mismatch input="
                                      << i << " base=" << metadata_base
                                      << " retained="
                                      << input_metadata[i]->sstable_ids.size()
                                      << " physical="
                                      << input_runs[i].sst_paths.size() << std::endl;
                        });
                        std::abort();
                    }
                    size_t candidate_page =
                        input_metadata[i]->find_candidate_page(
                            *durable_key_frontier);
                    if (candidate_page != SIZE_MAX && input_metadata[i]->has_multi_versions)
                        RewindCompactionVersionGroup(*input_metadata[i], input_runs[i].sst_paths,
                            *durable_key_frontier, candidate_page, metadata_base);
                    size_t raw = candidate_page == SIZE_MAX
                        ? metadata_base
                        : metadata_base +
                            candidate_page / BucketMetadata::PAGES_PER_SSTABLE;
                    // Never outrun the merge reader even if corrupt fences
                    // overstate progress.  This is intentionally redundant
                    // with the key ordering invariant and makes the safe side
                    // of any disagreement explicit.
                    const size_t cursor_limit =
                        fragment_progress[frontier_part][i];
                    raw = std::min(raw, cursor_limit);
                    // Keep one physical source SST until terminal commit. This
                    // makes every checkpoint a conventional nonempty run on
                    // recovery and leaves the final ID/marker retirement to
                    // the existing exact route-transfer boundary.
                    if (!input_runs[i].sst_paths.empty())
                        raw = std::min(raw, input_runs[i].sst_paths.size() - 1);
                    size_t target = raw;
                    std::optional<BucketMetadata> trimmed;
                    while (target > metadata_base) {
                        trimmed = input_metadata[i]->trim_sstable_prefix(
                            target - metadata_base);
                        if (trimmed.has_value()) break;
                        --target;
                    }
                    if (target <= metadata_base || !trimmed.has_value())
                        continue;
                    if (trimmed->sstable_ids.size() !=
                        input_runs[i].sst_paths.size() - target) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                            log << "[compaction] FATAL: progressive source "
                                         "metadata suffix mismatch input="
                                      << i << " target=" << target
                                      << " retained="
                                      << trimmed->sstable_ids.size()
                                      << " physical="
                                      << input_runs[i].sst_paths.size() << std::endl;
                        });
                        std::abort();
                    }

                    if (commit.retire_source_files) {
                        persist(
                            [&] {
                                return trimmed->save_runmeta_atomic(
                                    data_directory);
                            },
                            "fragment-source-meta");
                    }
                    // One immutable suffix is shared by the database map and
                    // this compaction's frontier. Readers that still hold the
                    // previous image release it naturally by refcount.
                    auto shared_suffix =
                        std::allocate_shared<BucketMetadata>(
                            BucketMetadataAllocator<BucketMetadata>{},
                            std::move(*trimmed));
                    metadata_advances.push_back(
                        MetadataAdvance{i, target, shared_suffix});
                    commit.sources.push_back(std::move(shared_suffix));
                    if (commit.retire_source_files) {
                        std::vector<std::string> retired_paths;
                        for (size_t s = metadata_base; s < target; ++s)
                            retired_paths.push_back(input_runs[i].sst_paths[s]);
                        retired_sst_paths.push_back({input_metadata[i]->physical_files,
                                                     std::move(retired_paths)});
                    }
                }

                // The owner publishes destination + source suffixes under one
                // resolver lifetime generation. Old view-only snapshots decay
                // by shared ownership. A physical source-prefix retirement
                // additionally drains source readers before names disappear.
                const size_t source_view_updates = commit.sources.size();
                const size_t source_file_updates =
                    commit.retire_source_files ? source_view_updates : 0;
                on_fragment_commit(std::move(commit));
                for (MetadataAdvance& advance : metadata_advances) {
                    input_metadata[advance.input_index] =
                        std::move(advance.suffix);
                    fragment_retired[advance.input_index] =
                        advance.absolute_sst_frontier;
                }
                // A fresh upper output starts read-suppressed so no route can
                // name data before its first durable metadata image exists.
                // This callback has now published that image. Unsuppress at
                // this boundary, before QueueBottomEpochRoutes can install an
                // output route and retire its source route. Waiting for the
                // terminal registration left a real zero-candidate window:
                // the packed output witness existed but Get deliberately
                // filtered it until the whole merge completed.
                if (output_value_read_guard.active) {
                    trl_map->SetValueReadSuppressed(route_output_num, false);
                    output_value_read_guard.active = false;
                }
                for (const auto& prefix : retired_sst_paths) {
                    for (const std::string& path : prefix.paths)
                        RetireSstAndTrl(path, prefix.files);
                }
                if (source_file_updates != 0)
                    progressive_source_committed = true;
                if (current_io_retry_context != nullptr) {
                    current_io_retry_context->NotifyForTesting("compaction-durable-fragment");
                    if (source_file_updates != 0)
                        current_io_retry_context->NotifyForTesting("compaction-source-prefix-retired");
                    // This committed fragment is also a bounded terminal
                    // producer boundary, including a partition's final seal.
                    current_io_retry_context->ThrowIfCompactionStopped();
                }
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                    log << "[tiering] fragment-commit out=" << output_bucket_id
                              << " sealed-ssts=" << sealed_sstables
                              << " source-view-updates=" << source_view_updates
                              << " source-file-updates=" << source_file_updates
                              << std::endl;
                });
                // With whole-level retirement, the crash boundary is the
                // durable output fragment itself: the source intentionally has
                // no durable metadata update and remains completely
                // recoverable from its full on-disk image.
                const bool bottom_fragment_boundary =
                    bottom_route_transfer && whole_source_level_retirement;
                if (source_file_updates != 0 || bottom_fragment_boundary) {
                    static std::atomic<long> crash_any_countdown{[] {
                        const char* e = std::getenv(
                            "AXIOM_CRASH_AFTER_SOURCE_FRAGMENT_COMMITS");
                        return e ? std::max<long>(0, std::strtol(e, nullptr, 10)) : 0;
                    }()};
                    static std::atomic<long> crash_bottom_countdown{[] {
                        const char* e = std::getenv(
                            "AXIOM_CRASH_AFTER_BOTTOM_SOURCE_FRAGMENT_COMMITS");
                        return e ? std::max<long>(0, std::strtol(e, nullptr, 10)) : 0;
                    }()};
                    auto count_down = [](std::atomic<long>& counter) {
                        long remaining = counter.load(std::memory_order_relaxed);
                        while (remaining > 0 &&
                               !counter.compare_exchange_weak(
                                   remaining, remaining - 1,
                                   std::memory_order_acq_rel,
                                   std::memory_order_relaxed)) {}
                        return remaining == 1;
                    };
                    const bool injected =
                        (source_file_updates != 0 &&
                         count_down(crash_any_countdown)) ||
                        (bottom_route_transfer &&
                         count_down(crash_bottom_countdown));
                    if (injected) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                            log << "[tiering] injected crash after durable "
                                         "fragment commit scope="
                                      << (bottom_route_transfer ? "bottom" : "upper")
                                      << std::endl;
                        });
                        _exit(86);
                    }
                }
            };
    }

    // Label the source-generation storage that survives beside the output
    // until commit. This is bounded per level (no per-key state) and is
    // telemetry only. In relabel mode the resident bottom level survives and
    // changes identity, so it is not retirement debt; the graded source is.
    struct RetiringLevelGuard {
        TRLMap* map = nullptr;
        std::vector<uint32_t> levels;
        bool active = true;
        ~RetiringLevelGuard() {
            if (!active || map == nullptr) return;
            for (uint32_t level : levels) map->AdjustRetiringLevel(level, -1);
        }
        void Retired() {
            if (!active || map == nullptr) return;
            for (uint32_t level : levels) map->AdjustRetiringLevel(level, -1);
            active = false;
        }
    } retiring_level_guard;
    retiring_level_guard.map = trl_map;
    if (trl_map != nullptr && !same_tier_coalescence)
        for (uint32_t level : consumed_source_levels) {
            retiring_level_guard.levels.push_back(level);
            trl_map->AdjustRetiringLevel(level, 1);
        }
    if (trl_map != nullptr && consumed_level_idx2 >= 0 && resident_input_idx < 0 &&
        consumed_level_idx2 != consumed_level_idx) {
        retiring_level_guard.levels.push_back(static_cast<uint32_t>(consumed_level_idx2));
        trl_map->AdjustRetiringLevel(static_cast<uint32_t>(consumed_level_idx2), 1);
    }
    if (route_epoch_transfer) {
        bottom_epoch_transfer.source_retirement_epoch =
            trl_map->BeginPublishedRouteSourceRetirement(
                static_cast<uint32_t>(consumed_level_idx));
    }

    // Establish the reader-generation boundary before ANY route mutation.
    // First-bottom creation flips routes behind sealed output during the body;
    // established-bottom and upper transfers mutate them at commit. One
    // bracket covers both without making their different timings observable
    // to the lifetime protocol.
    if (on_route_retirement_begin) on_route_retirement_begin();

    PhaseTrace producer_trace(output_bucket_id);
    producer_trace.Mark("merge.producers.begin");
    std::vector<PartitionOutput> parts;
    if (current_io_retry_context != nullptr)
        current_io_retry_context->NotifyForTesting(P_eff == 1
            ? "compaction-range-unpartitioned" : "compaction-range-partitioned");
    if (P_eff == 1) {
        // Unpartitioned: one body call over the full range, id block base 0
        // — byte-identical to the pre-extraction merge.
        parts.resize(1);
        if (!MergePartition(data_directory, output_bucket_id, input_runs,
                            /*first_sstable_id=*/0, pages_before_flush,
                            chunk_num_pages, zstd_compression_level,
                            align_small_records, trl_map,
                            body_flip_inputs, routed_inputs, route_output_num,
                            parts[0], error,
                            /*lower_bound=*/{}, /*upper_bound=*/{}, /*max_sstables=*/0,
                            resident_input_idx, body_refresh_resident_routes,
                            refresh_source_routes ? &refresh_source_values : nullptr,
                            overlap_input_idx,
                            (seal_active || progressive_fragments) ? &seal_shared : nullptr, 0,
                            seal_active ? &on_seal_publish : nullptr,
                            progressive_fragments ? &durable_seal_handler : nullptr,
                            exact_route_retirement,
                            emit_transfer_trl,
                            reader_prefetch,
                            cooperative_read_pipeline,
                            inline_transfer_ptr, 0,
                            bottom_epoch_transfer_ptr, reader_chunk_bytes,
                            weighted_reader_buffers, optional_io,
                            output_record_format, min_seq,
                            (trl_map == nullptr || inline_route_transfer || route_epoch_transfer ||
                             exact_route_retirement)
                                ? tombstone_gc_before : 0,
                            (trl_map == nullptr || inline_route_transfer || route_epoch_transfer ||
                             exact_route_retirement) && range_coverage
                                ? &range_coverage->index() : nullptr, output_file_number, retention,
                                merge_operators, (!range_coverage || trl_map == nullptr || inline_route_transfer ||
                                    route_epoch_transfer || exact_route_retirement) ? merge_before : 0,
                                compaction_filters, output_tier >= 0 &&
                                    static_cast<size_t>(output_tier) + 1 == bucket_id_allocator->NumTiers())) {
            // A defensive false result must not restart a partially published
            // merge. Checked body failures normally throw after latching.
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: merge body failed (" << output_bucket_id
                          << "): " << error.message() << std::endl;
            });
            FailIoTerminal(error ? error.value() : EIO, "compaction-merge-body");
        }
    } else {
        // Per-partition contiguous sstable subsets per input: records with
        // keys in [lo, hi) can only START in sstables [s_lo, s_hi]; one extra
        // sstable is included for a final record whose tail straddles out of
        // s_hi (its key still belongs to this partition).
        const std::vector<uint8_t> kNoBound;
        // Fence pointers for each input run, loaded once per merge (not per
        // partition). Used only to pick a start page; a load failure degrades to
        // the previous scan-from-the-subset-start behavior, never to a wrong
        // result.
        const auto& input_meta = input_metadata;
        std::vector<char> input_meta_ok(input_bucket_ids.size(), 1);
        auto subset_for = [&](size_t i, const std::vector<uint8_t>& lo,
                              const std::vector<uint8_t>& hi) {
            if (i >= disk_input_count) return input_runs[i];
            const auto& paths = input_runs[i].sst_paths;
            const size_t m = paths.size();
            if (m == 0) return input_runs[i];
            size_t s_lo = 0, s_hi = 0;
            const bool have_sst_keys = i < input_first_keys.size() &&
                input_first_keys[i].size() == m;
            if (have_sst_keys) {
                const auto& fks = input_first_keys[i];
                for (size_t s = 1; s < m; ++s) {
                    if (!lo.empty() && !(lo < fks[s])) s_lo = s;
                    if (hi.empty() || fks[s] < hi) s_hi = s;
                }
            } else {
                // Planning metadata was valid but this optional SST-header
                // optimization was not. Read the full run and seek by its
                // persisted chunk fences below.
                s_lo = 0;
                s_hi = m - 1;
            }
            static const bool seek_disabled =
                std::getenv("AXIOM_NO_MERGE_SEEK") != nullptr;
            size_t candidate = SIZE_MAX;
            if (!lo.empty() && input_meta_ok[i] &&
                (!seek_disabled || input_meta[i]->has_multi_versions)) {
                candidate = input_meta[i]->find_candidate_page(lo);
                if (candidate != SIZE_MAX && input_meta[i]->has_multi_versions) {
                    RewindCompactionVersionGroup(*input_meta[i], paths, lo, candidate);
                    s_lo = std::min(s_lo, candidate / BucketMetadata::PAGES_PER_SSTABLE);
                }
            }
            const size_t s_end = std::min(s_hi + 1, m - 1);
            PartitionInputRun run;
            run.vpmeta_path = input_runs[i].vpmeta_path;
            run.recency_rank = input_runs[i].recency_rank;
            run.record_format = input_runs[i].record_format;
            run.page_format = input_runs[i].page_format;
            run.checksum_kind = input_runs[i].checksum_kind;
            run.record_base_seq = input_runs[i].record_base_seq;
            run.legacy_sequence = input_runs[i].legacy_sequence;
            run.skip_leading_partial = input_runs[i].skip_leading_partial || (s_lo > 0);
            run.source_sst_begin = s_lo;
            run.source_extents = input_runs[i].source_extents;
            run.sst_paths.assign(paths.begin() + static_cast<ptrdiff_t>(s_lo),
                                 paths.begin() + static_cast<ptrdiff_t>(s_end + 1));
            // Skip straight to the page holding the lower bound instead of
            // reading every page before it off the device to discard it.
            // The candidate has been rewound to the newest member of a
            // multi-page version group when necessary. Page
            // indices are run-global, the reader's are subset-relative, hence the
            // s_lo rebase. SIZE_MAX means lo precedes every page => start at 0.
            if (!seek_disabled) {
                if (candidate != SIZE_MAX) {
                    const uint64_t base =
                        static_cast<uint64_t>(s_lo) * BucketMetadata::PAGES_PER_SSTABLE;
                    if (static_cast<uint64_t>(candidate) > base)
                        run.start_page = static_cast<uint64_t>(candidate) - base;
                }
            }
            if (weighted_reader_buffers) {
                const uint64_t base = static_cast<uint64_t>(s_lo) *
                    BucketMetadata::PAGES_PER_SSTABLE;
                const uint64_t first_page = run.start_page > UINT64_MAX - base
                    ? UINT64_MAX : base + run.start_page;
                uint64_t end_page = UINT64_MAX;
                if (!hi.empty()) {
                    const size_t end_candidate = input_meta[i]->find_candidate_page(hi);
                    // SIZE_MAX means hi precedes this run. Inspecting the
                    // initial page still costs one refill; it does not assign
                    // this input the bytes of its entire out-of-range suffix.
                    end_page = end_candidate == SIZE_MAX ? first_page
                        : static_cast<uint64_t>(end_candidate) + 1u;
                }
                run.reader_page_weight = detail::EstimateReaderPageWeight(
                    input_meta[i]->chunks.begin(), input_meta[i]->chunks.end(),
                    first_page, end_page);
            }
            return run;
        };

        parts.resize(static_cast<size_t>(P_eff));
        std::vector<std::error_code> perrs(static_cast<size_t>(P_eff));
        std::vector<char> pok(static_cast<size_t>(P_eff), 0);
        // Progressive retirement must materialize every partition's source
        // view before workers start.
        // Progressive fragment commits rebase input_metadata as source
        // prefixes retire; no worker may still be consulting that mutable
        // metadata to derive its initial seek position at that point.
        // Streaming source metadata is immutable until all producers join;
        // build those source views inside the bounded worker instead. Queued
        // overdecomposed ordinals then own no input-count-sized path copies.
        std::vector<std::vector<PartitionInputRun>> partition_inputs(
            streaming_route_transfer ? 0 : static_cast<size_t>(P_eff));
        for (size_t ordinal = 0;
             ordinal < partition_inputs.size(); ++ordinal) {
            const std::vector<uint8_t>& lo =
                ordinal == 0 ? kNoBound : splitters[ordinal - 1];
            const std::vector<uint8_t>& hi =
                ordinal + 1 == static_cast<size_t>(P_eff)
                    ? kNoBound : splitters[ordinal];
            auto& prepared = partition_inputs[ordinal];
            prepared.reserve(input_runs.size());
            for (size_t i = 0; i < input_runs.size(); ++i)
                prepared.push_back(subset_for(i, lo, hi));
        }
        auto dispatch_begin = std::chrono::steady_clock::now();
        std::atomic<uint64_t> first_start_ns{UINT64_MAX};
        std::atomic<uint64_t> last_start_ns{0};
        IoRetryContext* const merge_retry_context = current_io_retry_context;
        IoRetryJob* const merge_retry_job = current_io_retry_job;
        const DiagnosticContext merge_diagnostics = current_diagnostic_context;
        auto merge_task = [&](size_t ordinal) {
          DiagnosticScope diagnostic_scope(merge_diagnostics);
          IoRetryScope retry_scope(merge_retry_context, merge_retry_job);
          try {
            const uint64_t delay_ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - dispatch_begin).count());
            uint64_t earliest = first_start_ns.load(std::memory_order_relaxed);
            while (delay_ns < earliest && !first_start_ns.compare_exchange_weak(
                    earliest, delay_ns, std::memory_order_relaxed)) {}
            UpdateInlinePeak(last_start_ns, delay_ns);
            const int p = static_cast<int>(ordinal);
            const std::vector<uint8_t>& lo =
                (p == 0) ? kNoBound : splitters[ordinal - 1];
            const std::vector<uint8_t>& hi =
                (p == P_eff - 1) ? kNoBound : splitters[ordinal];
            std::vector<PartitionInputRun> worker_inputs;
            if (streaming_route_transfer) {
                worker_inputs.reserve(input_runs.size());
                for (size_t i = 0; i < input_runs.size(); ++i)
                    worker_inputs.push_back(subset_for(i, lo, hi));
            }
            const std::vector<PartitionInputRun>& my_inputs = streaming_route_transfer
                ? worker_inputs : partition_inputs[ordinal];
            pok[ordinal] = MergePartition(
                data_directory, output_bucket_id, my_inputs,
                ordinal * id_block, pages_before_flush, chunk_num_pages,
                zstd_compression_level, align_small_records, trl_map,
                body_flip_inputs, routed_inputs, route_output_num,
                parts[ordinal], perrs[ordinal],
                lo, hi, id_block, resident_input_idx, body_refresh_resident_routes,
                refresh_source_routes ? &refresh_source_values : nullptr,
                overlap_input_idx,
                (seal_active || progressive_fragments) ? &seal_shared : nullptr,
                ordinal, seal_active ? &on_seal_publish : nullptr,
                progressive_fragments ? &durable_seal_handler : nullptr,
                exact_route_retirement, emit_transfer_trl,
                reader_prefetch, cooperative_read_pipeline,
                inline_transfer_ptr, ordinal,
                bottom_epoch_transfer_ptr, reader_chunk_bytes,
                weighted_reader_buffers, optional_io,
                output_record_format, min_seq,
                (trl_map == nullptr || inline_route_transfer || route_epoch_transfer ||
                 exact_route_retirement)
                    ? tombstone_gc_before : 0,
                (trl_map == nullptr || inline_route_transfer || route_epoch_transfer ||
                 exact_route_retirement) && range_coverage
                    ? &range_coverage->index() : nullptr, output_file_number, retention,
                    merge_operators, (!range_coverage || trl_map == nullptr || inline_route_transfer ||
                        route_epoch_transfer || exact_route_retirement) ? merge_before : 0,
                    compaction_filters, output_tier >= 0 &&
                        static_cast<size_t>(output_tier) + 1 == bucket_id_allocator->NumTiers()) ? 1 : 0;
          } catch (const IoShutdownError& failure) {
              perrs[ordinal] = failure.code();
              pok[ordinal] = 0;
          } catch (const CompactionStopped&) {
              perrs[ordinal] = std::make_error_code(std::errc::operation_canceled);
              pok[ordinal] = 0;
          }
          // Wake a sibling retained I/O retry before the coordinator joins it.
          // All MergePartition locals have already unwound; no request/queue
          // mutex is held here; this typed failure does not escape a legacy
          // std::thread. Generic mutation exceptions remain a separate audit.
          if (!pok[ordinal] && perrs[ordinal] != std::errc::operation_canceled &&
              merge_retry_context != nullptr) {
              merge_retry_context->BeginFailure(perrs[ordinal] ? perrs[ordinal].value() : EIO);
          }
        };
        if (compaction_executor != nullptr) {
            try {
                dispatch_begin = std::chrono::steady_clock::now();
                const auto work_class = optional_io && !io_gate_required_work
                    ? CompactionExecutor::WorkClass::kOptional
                    : CompactionExecutor::WorkClass::kRequired;
                const CompactionExecutor::DispatchFailure dispatch_failure = [](std::exception_ptr failure) {
                    FailCompactionException(failure, "compaction-range-dispatch");
                };
                if (range_dispatch_gate != nullptr && *range_dispatch_gate)
                    compaction_executor->RunGated(static_cast<size_t>(P_eff), merge_task,
                        work_class, *range_dispatch_gate, dispatch_failure);
                else
                    compaction_executor->Run(static_cast<size_t>(P_eff), merge_task,
                        work_class, dispatch_failure);
            } catch (const IoShutdownError&) {
                throw;
            } catch (const CompactionStopped&) {
                throw;
            } catch (const std::exception& ex) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: cooperative merge executor: "
                              << ex.what() << std::endl;
                });
                std::abort();
            }
        } else {
            // Direct/legacy callers retain their former per-merge fan-out.
            std::vector<std::thread> workers;
            workers.reserve(static_cast<size_t>(P_eff));
            struct JoinRanges {
                std::vector<std::thread>& workers;
                ~JoinRanges() { for (auto& worker : workers) if (worker.joinable()) worker.join(); }
            } join_ranges{workers};
            try {
                for (int p = 0; p < P_eff; ++p)
                    workers.emplace_back(merge_task, static_cast<size_t>(p));
            } catch (...) {
                const auto failure = std::current_exception();
                // Stop retained retries before joining the already-created
                // prefix; thread creation failure cannot strand borrowers.
                try { FailCompactionException(failure, "compaction-range-start"); }
                catch (...) {
                    for (auto& worker : workers) if (worker.joinable()) worker.join();
                    throw;
                }
            }
            for (auto& worker : workers) worker.join();
        }
        {
            LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] range-queue out=" << output_bucket_id
                     << " tasks=" << P_eff
                     << " active-cap=" << std::min(static_cast<size_t>(P_eff),
                                                    aggregate_range_workers)
                     << " first-start-us=" << first_start_ns.load() / 1000u
                     << " last-start-us=" << last_start_ns.load() / 1000u << '\n';
            });
        }
        // Every range has joined. Preserve the concrete first failed result;
        // a fresh whole-merge retry could replay already-published mutations.
        for (int p = 0; p < P_eff; ++p) {
            if (!pok[static_cast<size_t>(p)]) {
                if (merge_retry_context != nullptr) merge_retry_context->ThrowIfCompactionStopped();
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: merge partition " << p << " of "
                              << P_eff << " failed (" << output_bucket_id << "): "
                              << perrs[static_cast<size_t>(p)].message() << std::endl;
                });
                const auto failure = perrs[static_cast<size_t>(p)];
                FailIoTerminal(failure ? failure.value() : EIO, "compaction-merge-partition");
            }
        }
    }

    producer_trace.Mark("merge.producers.complete");
    if (route_epoch_transfer) {
        try {
            WaitBottomEpochRoutes(bottom_epoch_transfer);
            const auto reclaim_begin = std::chrono::steady_clock::now();
            trl_map->FinishPublishedRouteSourceRetirement(
                *bottom_epoch_transfer.source_retirement_epoch);
            bottom_epoch_transfer.retirement_reclaim_ns =
                static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - reclaim_begin).count());
            bottom_epoch_transfer.retirement_wall_ns =
                bottom_epoch_transfer.retirement_begin.time_since_epoch().count() == 0
                    ? 0
                    : static_cast<uint64_t>(
                          std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() -
                              bottom_epoch_transfer.retirement_begin).count());
            // Range readers/writers have joined and the route batch plus its
            // deferred source reclamation are complete.  Return shared
            // pipeline headroom before commit-only metadata work.
            compaction_workspace_reservation.Reset();
        } catch (const IoShutdownError&) {
            throw;
        } catch (const CompactionStopped&) {
            throw;
        } catch (const std::exception& ex) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: route-epoch pipeline: "
                          << ex.what() << std::endl;
            });
            std::abort();
        }
        if (bottom_epoch_transfer.memory_peak_bytes >
            bottom_epoch_transfer.memory_limit_bytes) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: route-epoch transient peak "
                          << bottom_epoch_transfer.memory_peak_bytes
                          << " exceeds shared route-memory gate "
                          << bottom_epoch_transfer.memory_limit_bytes
                          << std::endl;
            });
            std::abort();
        }
        uint64_t omitted_routes = 0;
        for (const PartitionOutput& part : parts)
            omitted_routes += part.route_relocations_omitted;
        const uint64_t producer_create_ops =
            bottom_epoch_transfer.producer_create_ops.load(
                std::memory_order_relaxed);
        const uint64_t producer_create_ns =
            bottom_epoch_transfer.producer_create_ns.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_ops =
            bottom_epoch_transfer.producer_write_ops.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_bytes =
            bottom_epoch_transfer.producer_write_bytes.load(
                std::memory_order_relaxed);
        const uint64_t producer_payload_bytes =
            bottom_epoch_transfer.producer_payload_bytes.load(
                std::memory_order_relaxed);
        const uint64_t producer_padding_bytes =
            bottom_epoch_transfer.producer_padding_bytes.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_ns =
            bottom_epoch_transfer.producer_write_ns.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_queue_wait_ns =
            bottom_epoch_transfer.producer_write_queue_wait_ns.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_reuse_wait_ns =
            bottom_epoch_transfer.producer_write_reuse_wait_ns.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_drain_ns =
            bottom_epoch_transfer.producer_write_drain_ns.load(
                std::memory_order_relaxed);
        const uint64_t producer_write_tasks =
            bottom_epoch_transfer.producer_write_tasks.load(
                std::memory_order_relaxed);
        const uint64_t producer_close_ns =
            bottom_epoch_transfer.producer_close_ns.load(
                std::memory_order_relaxed);
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-epoch profile "
                      << output_bucket_id
                      << " scope=" << (upper_route_transfer ? "upper" : "bottom")
                      << " producer-partitions="
                      << bottom_epoch_transfer.producer_partitions.load(
                             std::memory_order_relaxed)
                      << " route-cohorts="
                      << bottom_epoch_transfer.key_epochs.load(
                             std::memory_order_relaxed)
                      << " work-items="
                      << bottom_epoch_transfer.work_items.load(
                             std::memory_order_relaxed)
                      << " slices="
                      << bottom_epoch_transfer.tasks.load(
                             std::memory_order_relaxed)
                      << " whole-slices="
                      << bottom_epoch_transfer.whole_slices.load(
                             std::memory_order_relaxed)
                      << " peak-active-tasks="
                      << bottom_epoch_transfer.peak_active_tasks
                      << " peak-active-retirements="
                      << bottom_epoch_transfer.peak_active_retirements
                      << " peak-admitted-domains="
                      << bottom_epoch_transfer.peak_admitted_domains
                      << " partial-slices="
                      << bottom_epoch_transfer.partial_slices.load(
                             std::memory_order_relaxed)
                      << " adaptive-slices="
                      << bottom_epoch_transfer.adaptive_slices.load(
                             std::memory_order_relaxed)
                      << " target-tasks-peak="
                      << bottom_epoch_transfer.target_tasks_peak.load(
                             std::memory_order_relaxed)
                      << " batches="
                      << bottom_epoch_transfer.batches.load(
                             std::memory_order_relaxed)
                      << " output-routes="
                      << bottom_epoch_transfer.output_routes.load(
                             std::memory_order_relaxed)
                      << " source-routes="
                      << bottom_epoch_transfer.source_routes.load(
                             std::memory_order_relaxed)
                      << " inserted-routes="
                      << bottom_epoch_transfer.inserted_routes.load(
                             std::memory_order_relaxed)
                      << " reused-routes="
                      << bottom_epoch_transfer.reused_routes.load(
                             std::memory_order_relaxed)
                      << " refreshed-routes="
                      << bottom_epoch_transfer.refreshed_routes.load(
                             std::memory_order_relaxed)
                      << " fused-routes="
                      << bottom_epoch_transfer.fused_routes.load(
                             std::memory_order_relaxed)
                      << " removed-routes="
                      << bottom_epoch_transfer.removed_routes.load(
                             std::memory_order_relaxed)
                      << " deferred-routes="
                      << bottom_epoch_transfer.deferred_routes.load(
                             std::memory_order_relaxed)
                      << " retired-routes="
                      << bottom_epoch_transfer.retired_routes.load(
                             std::memory_order_relaxed)
                      << " retired-domains="
                      << bottom_epoch_transfer.retired_domains.load(
                             std::memory_order_relaxed)
                      << " retirement="
                      << bottom_epoch_transfer.retirement_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s retirement-wall="
                      << bottom_epoch_transfer.retirement_wall_ns / 1e9
                      << "s retirement-reclaim="
                      << bottom_epoch_transfer.retirement_reclaim_ns / 1e9
                      << "s"
                      << " omitted-routes=" << omitted_routes
                      << " involved-entries="
                      << bottom_epoch_transfer.involved_entries
                      << " transient-bits-per-entry="
                      << kRouteTransientBitsPerEntry
                      << " population-budget-bytes="
                      << bottom_epoch_transfer.population_budget_bytes
                      << " memory-peak-bytes="
                      << bottom_epoch_transfer.memory_peak_bytes
                      << " map-debt-peak-bytes="
                      << bottom_epoch_transfer.map_debt_peak_bytes
                      << " map-transient-reserve-peak-bytes="
                      << bottom_epoch_transfer
                             .map_transient_reserve_peak_bytes
                      << " destination-bits-per-entry="
                      << bottom_epoch_transfer.destination_bits_per_entry
                      << " scratch-peak-bytes="
                      << bottom_epoch_transfer.scratch_peak_bytes.load(
                             std::memory_order_relaxed)
                      << " memory-limit-bytes="
                      << bottom_epoch_transfer.memory_limit_bytes
                      << " memory-deferrals="
                      << bottom_epoch_transfer.memory_deferrals.load(
                             std::memory_order_relaxed)
                      << " memory-admission-wait="
                      << bottom_epoch_transfer.memory_wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s read="
                      << bottom_epoch_transfer.read_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s sort="
                      << bottom_epoch_transfer.sort_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s insert="
                      << bottom_epoch_transfer.insert_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s fused="
                      << bottom_epoch_transfer.fused_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s remove="
                      << bottom_epoch_transfer.remove_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s" << std::endl;
        });

        const uint64_t activity_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                bottom_epoch_transfer.activity_sample -
                bottom_epoch_transfer.activity_begin).count());
        const uint64_t inserted_routes =
            bottom_epoch_transfer.inserted_routes.load(
                std::memory_order_relaxed);
        const uint64_t resident_entries_read =
            bottom_epoch_transfer.insert_resident_entries_read.load(
                std::memory_order_relaxed);
        const uint64_t result_entries_written =
            bottom_epoch_transfer.insert_result_entries_written.load(
                std::memory_order_relaxed);
        const uint64_t fused_routes =
            bottom_epoch_transfer.fused_routes.load(
                std::memory_order_relaxed);
        const uint64_t fused_resident_entries_read =
            bottom_epoch_transfer.fused_resident_entries_read.load(
                std::memory_order_relaxed);
        const uint64_t fused_result_entries_written =
            bottom_epoch_transfer.fused_result_entries_written.load(
                std::memory_order_relaxed);
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-epoch log "
                       << output_bucket_id
                       << " activity=" << activity_ns / 1e9 << "s"
                       << " target-lanes="
                       << bottom_epoch_transfer.activity_target
                       << " average-lanes="
                       << (activity_ns == 0 ? 0.0 :
                           static_cast<double>(
                               bottom_epoch_transfer.activity_lane_ns) /
                               activity_ns)
                       << " zero-active="
                       << bottom_epoch_transfer.activity_zero_ns / 1e9 << "s"
                       << " below-target="
                       << bottom_epoch_transfer.activity_below_target_ns / 1e9
                       << "s inner-parallel-domains="
                       << bottom_epoch_transfer.inner_parallel_domains.load(std::memory_order_relaxed)
                       << " inner-tasks="
                       << bottom_epoch_transfer.inner_tasks.load(std::memory_order_relaxed)
                       << " inner-peak-lanes="
                       << bottom_epoch_transfer.inner_peak_lanes.load(std::memory_order_relaxed)
                       << " inner-partition="
                       << bottom_epoch_transfer.inner_partition_ns.load(std::memory_order_relaxed) / 1e9
                       << "s producer-create-ops=" << producer_create_ops
                       << " producer-create-open=" << producer_create_ns / 1e9
                       << "s"
                       << " producer-write-ops=" << producer_write_ops
                       << " producer-physical-bytes=" << producer_write_bytes
                       << " producer-payload-bytes=" << producer_payload_bytes
                       << " producer-padding-bytes=" << producer_padding_bytes
                       << " scratch-peak-bytes="
                       << bottom_epoch_transfer.scratch_peak_bytes.load(
                              std::memory_order_relaxed)
                       << " producer-write=" << producer_write_ns / 1e9 << "s"
                       << " producer-write-tasks=" << producer_write_tasks
                       << " producer-write-task-limit="
                       << bottom_epoch_transfer.producer_write_task_limit
                       << " producer-write-tasks-peak="
                       << bottom_epoch_transfer.producer_write_tasks_peak
                       << " producer-write-queue-wait="
                       << producer_write_queue_wait_ns / 1e9 << "s"
                       << " producer-write-reuse-wait="
                       << producer_write_reuse_wait_ns / 1e9 << "s"
                       << " producer-write-final-drain="
                       << producer_write_drain_ns / 1e9 << "s"
                       << " producer-close=" << producer_close_ns / 1e9 << "s"
                       << " producer-stage-flushes="
                       << bottom_epoch_transfer.producer_stage_flushes.load(
                              std::memory_order_relaxed)
                       << " producer-stage-records="
                       << bottom_epoch_transfer.producer_stage_records.load(
                              std::memory_order_relaxed)
                       << " producer-stage-deferred-flushes="
                       << bottom_epoch_transfer
                              .producer_stage_deferred_flushes.load(
                                  std::memory_order_relaxed)
                       << " producer-stage-deferred-records="
                       << bottom_epoch_transfer
                              .producer_stage_deferred_records.load(
                                  std::memory_order_relaxed)
                       << " producer-stage-backpressure-flushes="
                       << bottom_epoch_transfer
                              .producer_stage_backpressure_flushes.load(
                                  std::memory_order_relaxed)
                       << " producer-lock-acquisitions="
                       << bottom_epoch_transfer.producer_lock_acquisitions.load(
                              std::memory_order_relaxed)
                       << " producer-lock-contended="
                       << bottom_epoch_transfer.producer_lock_contended.load(
                              std::memory_order_relaxed)
                       << " producer-lock-wait="
                       << bottom_epoch_transfer.producer_lock_wait_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " consumer-open-ops="
                       << bottom_epoch_transfer.read_open_ops.load(
                              std::memory_order_relaxed)
                       << " consumer-open="
                       << bottom_epoch_transfer.read_open_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " consumer-read-ops="
                       << bottom_epoch_transfer.read_ops.load(
                              std::memory_order_relaxed)
                       << " consumer-read-peak-inflight="
                       << bottom_epoch_transfer.read_requests_peak.load(
                              std::memory_order_relaxed)
                       << " consumer-read-bytes="
                       << bottom_epoch_transfer.read_bytes.load(
                              std::memory_order_relaxed)
                       << " consumer-read-syscall="
                       << bottom_epoch_transfer.read_syscall_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " consumer-copy="
                       << bottom_epoch_transfer.read_copy_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " consumer-alloc="
                       << bottom_epoch_transfer.read_alloc_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " consumer-close="
                       << bottom_epoch_transfer.read_close_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " insert-chunk-rebuilds="
                       << bottom_epoch_transfer.insert_lock_acquisitions.load(
                              std::memory_order_relaxed)
                       << " insert-lock-contended="
                       << bottom_epoch_transfer.insert_lock_contended.load(
                              std::memory_order_relaxed)
                       << " insert-lock-wait="
                       << bottom_epoch_transfer.insert_lock_wait_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " insert-lock-hold="
                       << bottom_epoch_transfer.insert_lock_hold_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " insert-resident-read=" << resident_entries_read
                       << " insert-result-written=" << result_entries_written
                       << " insert-rebuild-amp="
                       << (inserted_routes == 0 ? 0.0 :
                           static_cast<double>(result_entries_written) /
                               inserted_routes)
                       << " insert-allocated-bytes="
                       << bottom_epoch_transfer.insert_allocated_bytes.load(
                              std::memory_order_relaxed)
                       << " insert-inplace-chunks="
                       << bottom_epoch_transfer.insert_inplace_chunks.load(std::memory_order_relaxed)
                       << " insert-inplace-newcomers="
                       << bottom_epoch_transfer.insert_inplace_newcomers.load(std::memory_order_relaxed)
                       << " insert-inplace-bytes-avoided="
                       << bottom_epoch_transfer.insert_inplace_allocation_bytes_avoided.load(std::memory_order_relaxed)
                       << " insert-stream-chunks="
                       << bottom_epoch_transfer.insert_stream_chunks.load(std::memory_order_relaxed)
                       << " fused-chunk-rebuilds="
                       << bottom_epoch_transfer.fused_lock_acquisitions.load(
                              std::memory_order_relaxed)
                       << " fused-lock-contended="
                       << bottom_epoch_transfer.fused_lock_contended.load(
                              std::memory_order_relaxed)
                       << " fused-lock-wait="
                       << bottom_epoch_transfer.fused_lock_wait_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " fused-lock-hold="
                       << bottom_epoch_transfer.fused_lock_hold_ns.load(
                              std::memory_order_relaxed) / 1e9 << "s"
                       << " fused-resident-read="
                       << fused_resident_entries_read
                       << " fused-result-written="
                       << fused_result_entries_written
                       << " fused-rebuild-amp="
                       << (fused_routes == 0 ? 0.0 :
                           static_cast<double>(fused_result_entries_written) /
                               fused_routes)
                       << " fused-allocated-bytes="
                       << bottom_epoch_transfer.fused_allocated_bytes.load(
                              std::memory_order_relaxed)
                       << '\n';
        });
    }

    if (inline_route_transfer) {
        PhaseTrace drain_trace(output_bucket_id);
        drain_trace.Mark("route.drain.begin");
        FlushAndWaitInlineRoutes(inline_transfer);
        drain_trace.Mark("route.drain.complete");
        if (streaming_route_transfer) {
            // Exercise loss of the RAM-only terminal blocks after their
            // routes have been applied, before final assembly/retirement.
            if (inline_transfer.stream_ram_tail_blocks != 0) {
                if (const char* crash = std::getenv("AXIOM_CRASH_AFTER_STREAM_ROUTE_FINISH"))
                    if (std::strcmp(crash, "1") == 0) ::_exit(88);
            }
            inline_transfer.ReleaseStreamingStorage();
            compaction_workspace_reservation.Reset();
        }
        const uint64_t journal_live =
            inline_transfer.journal_bytes.load(std::memory_order_relaxed);
        const uint64_t working_live =
            inline_transfer.working_bytes.load(std::memory_order_relaxed);
        if (journal_live != 0 || working_live != 0) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: in-band route memory remains journal="
                          << journal_live << " working=" << working_live << std::endl;
            });
            std::abort();
        }
        const uint64_t route_peak =
            inline_transfer.peak_total_route_bytes.load(
                std::memory_order_relaxed);
        if (route_peak > inline_transfer.transient_limit_bytes) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: in-band route transient peak "
                          << route_peak
                          << " exceeds population-derived limit "
                          << inline_transfer.transient_limit_bytes
                          << std::endl;
            });
            std::abort();
        }
        uint64_t omitted_routes = 0;
        for (const PartitionOutput& part : parts)
            omitted_routes += part.route_relocations_omitted;
        const auto publication_stats = inline_transfer.publication.GetStats();
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] in-band-route profile " << output_bucket_id
                      << " streaming=" << (streaming_route_transfer ? 1 : 0)
                      << " publish-wait=" << publication_stats.queue_wait_ns / 1e9 << "s"
                      << " publish-hold="
                      << (publication_stats.work_ns - inline_transfer.publish_enable_ns) / 1e9 << "s"
                      << " publish-enable=" << inline_transfer.publish_enable_ns / 1e9 << "s"
                      << " publish-requests=" << publication_stats.requests
                      << " publish-cohorts=" << publication_stats.cohorts
                      << " publish-max-cohort=" << publication_stats.max_cohort
                      << " overlap-tasks="
                      << inline_transfer.stream_overlapped_tasks.load(std::memory_order_relaxed)
                      << " early-blocks=" << inline_transfer.stream_early_blocks.load()
                      << " early-records=" << inline_transfer.stream_early_records.load()
                      << " ram-tail-blocks=" << inline_transfer.stream_ram_tail_blocks
                      << " opportunistic-tasks=" << inline_transfer.stream_partial_tasks
                      << " opportunistic-records=" << inline_transfer.stream_partial_records
                      << " peak-admitted=" << inline_transfer.stream_peak_active
                      << " inner-batches=" << inline_transfer.stream_inner_batches.load()
                      << " inner-tasks=" << inline_transfer.stream_inner_tasks.load()
                      << " inner-expanded-batches="
                      << inline_transfer.stream_inner_expanded_batches.load()
                      << " inner-16-batches=" << inline_transfer.stream_inner_sixteen_batches.load()
                      << " inner-max-lanes=" << inline_transfer.stream_inner_max_lanes.load()
                      << " fill=" << inline_transfer.stream_fill_ns.load() / 1e9 << "s"
                      << " fill-read=" << inline_transfer.stream_fill_read_ns.load() / 1e9 << "s"
                      << " fill-transpose=" << inline_transfer.stream_fill_transpose_ns.load() / 1e9 << "s"
                      << " fill-parallel-batches=" << inline_transfer.stream_parallel_fill_batches.load()
                      << " fill-max-lanes=" << inline_transfer.stream_fill_max_lanes.load()
                      << " fill-scratch-peak=" << inline_transfer.stream_fill_scratch_peak.load()
                      << " fill-disk-bytes=" << inline_transfer.stream_fill_disk_bytes.load()
                      << " inner-partition=" << inline_transfer.stream_inner_partition_ns.load() / 1e9 << "s"
                      << " bound-calls=" << inline_transfer.stream_bound_calls
                      << " bound=" << inline_transfer.stream_bound_ns / 1e9 << "s"
                      << " scatter="
                      << inline_transfer.stream_scatter_ns.load(std::memory_order_relaxed) / 1e9 << "s"
                      << " scatter-wait="
                      << inline_transfer.stream_scatter_wait_ns.load(std::memory_order_relaxed) / 1e9 << "s"
                      << " frontiers="
                      << inline_transfer.frontiers.load(std::memory_order_relaxed)
                      << " output-routes="
                      << inline_transfer.output_routes.load(std::memory_order_relaxed)
                      << " source-routes="
                      << inline_transfer.source_routes.load(std::memory_order_relaxed)
                      << " inserted-routes="
                      << inline_transfer.inserted_routes.load(
                             std::memory_order_relaxed)
                      << " reused-routes="
                      << inline_transfer.reused_routes.load(
                             std::memory_order_relaxed)
                      << " refreshed-routes="
                      << inline_transfer.refreshed_routes.load(
                             std::memory_order_relaxed)
                      << " fused-routes="
                      << inline_transfer.fused_routes.load(
                             std::memory_order_relaxed)
                      << " removed-routes="
                      << inline_transfer.removed_routes.load(
                             std::memory_order_relaxed)
                      << " deferred-routes="
                      << inline_transfer.deferred_routes.load(
                             std::memory_order_relaxed)
                      << " omitted-routes=" << omitted_routes
                      << " journal-peak-bytes="
                      << inline_transfer.peak_journal_bytes.load(
                             std::memory_order_relaxed)
                      << " working-peak-bytes="
                      << inline_transfer.peak_working_bytes.load(
                             std::memory_order_relaxed)
                      << " total-route-peak-bytes="
                      << route_peak
                      << " involved-entries="
                      << inline_transfer.involved_entries
                      << " transient-bits-per-entry="
                      << kRouteTransientBitsPerEntry
                      << " transient-limit-bytes="
                      << inline_transfer.transient_limit_bytes
                      << " working-fixed-reserve-bytes="
                      << inline_transfer.working_fixed_reserve_bytes
                      << " tasks="
                      << inline_transfer.tasks.load(std::memory_order_relaxed)
                      << " domain-bits=" << inline_transfer.domain_bits
                      << " task-target-bytes="
                      << inline_transfer.task_target_bytes
                      << " journal-limit-bytes="
                      << inline_transfer.journal_limit_bytes
                      << " producer-slice-records="
                      << inline_transfer.producer_slice_records
                      << " backpressure="
                      << inline_transfer.backpressure_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s width-freeze-wait="
                      << inline_transfer.width_freeze_wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s domain-predecessor-waits="
                      << inline_transfer.domain_predecessor_waits.load(
                             std::memory_order_relaxed)
                      << " domain-predecessor-wait="
                      << inline_transfer.domain_predecessor_wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s drain-start-bytes="
                      << inline_transfer.drain_start_bytes
                      << " drain-start-domains="
                      << inline_transfer.drain_start_domains
                      << " drain=" << inline_transfer.drain_ns / 1e9
                      << "s group="
                      << inline_transfer.group_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s insert="
                      << inline_transfer.insert_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s insert-locks="
                      << inline_transfer.insert_locks.acquisitions.load(
                             std::memory_order_relaxed)
                      << " insert-contended="
                      << inline_transfer.insert_locks.contended.load(
                             std::memory_order_relaxed)
                      << " insert-lock-wait="
                      << inline_transfer.insert_locks.wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s insert-lock-hold="
                      << inline_transfer.insert_locks.hold_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s insert-resident-read="
                      << inline_transfer.insert_locks.resident_entries_read.load(std::memory_order_relaxed)
                      << " insert-result-written="
                      << inline_transfer.insert_locks.result_entries_written.load(std::memory_order_relaxed)
                      << " insert-allocated-bytes="
                      << inline_transfer.insert_locks.allocated_bytes.load(std::memory_order_relaxed)
                      << " insert-inplace-chunks="
                      << inline_transfer.insert_locks.inplace_chunks.load(std::memory_order_relaxed)
                      << " insert-inplace-newcomers="
                      << inline_transfer.insert_locks.inplace_newcomers.load(std::memory_order_relaxed)
                      << " insert-inplace-bytes-avoided="
                      << inline_transfer.insert_locks.inplace_allocation_bytes_avoided.load(std::memory_order_relaxed)
                      << " insert-stream-chunks="
                      << inline_transfer.insert_locks.stream_chunks.load(std::memory_order_relaxed)
                      << " split-fused-parents="
                      << inline_transfer.insert_locks.split_fused_parents.load(
                             std::memory_order_relaxed)
                      << " split-fused-newcomers="
                      << inline_transfer.insert_locks.split_fused_newcomers.load(
                             std::memory_order_relaxed)
                      << " split-fused-resident="
                      << inline_transfer.insert_locks.split_fused_resident_entries.load(
                             std::memory_order_relaxed)
                      << " split-fused-peak-bytes="
                      << inline_transfer.insert_locks.split_fused_peak_bytes.load(
                             std::memory_order_relaxed)
                      << " split-fused-limit-bytes="
                      << inline_transfer.insert_locks.split_fused_limit_bytes.load(
                             std::memory_order_relaxed)
                      << " fused="
                      << inline_transfer.fused_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s fused-locks="
                      << inline_transfer.fused_locks.acquisitions.load(
                             std::memory_order_relaxed)
                      << " fused-contended="
                      << inline_transfer.fused_locks.contended.load(
                             std::memory_order_relaxed)
                      << " fused-lock-wait="
                      << inline_transfer.fused_locks.wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s fused-lock-hold="
                      << inline_transfer.fused_locks.hold_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s refresh="
                      << inline_transfer.refresh_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s remove="
                      << inline_transfer.remove_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s remove-locks="
                      << inline_transfer.remove_locks.acquisitions.load(
                             std::memory_order_relaxed)
                      << " remove-contended="
                      << inline_transfer.remove_locks.contended.load(
                             std::memory_order_relaxed)
                      << " remove-lock-wait="
                      << inline_transfer.remove_locks.wait_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s remove-lock-hold="
                      << inline_transfer.remove_locks.hold_ns.load(
                             std::memory_order_relaxed) / 1e9
                      << "s"
                      << " remove-resident-read="
                      << inline_transfer.remove_locks.resident_entries_read.load(std::memory_order_relaxed)
                      << " remove-result-written="
                      << inline_transfer.remove_locks.result_entries_written.load(std::memory_order_relaxed)
                      << " remove-allocated-bytes="
                      << inline_transfer.remove_locks.allocated_bytes.load(std::memory_order_relaxed)
                      << " remove-inplace-chunks="
                      << inline_transfer.remove_locks.inplace_chunks.load(std::memory_order_relaxed)
                      << " remove-inplace-bytes-avoided="
                      << inline_transfer.remove_locks.inplace_allocation_bytes_avoided.load(std::memory_order_relaxed)
                      << " remove-stream-chunks="
                      << inline_transfer.remove_locks.stream_chunks.load(std::memory_order_relaxed)
                      << std::endl;
        });
    }

    if (refresh_resident_routes)
        trl_map->FinishValueWidthRefresh(route_output_num);
    if (refresh_source_routes)
        trl_map->FinishValueWidthRefresh(refresh_source_values.front());
    const auto t_f2 = std::chrono::steady_clock::now();  // plan+merge body
    PhaseTrace commit_trace(output_bucket_id);

    // ---- commit assembly: concatenate partition outputs in partition order
    // (= id order = key order). Chunk page indices rebase from each
    // partition's id block to its SLOT base (the read path maps page/16384
    // to a POSITION in sstable_ids; the id value only names the file, so id
    // gaps are legal on disk). Every non-final partition's bitmap pads to
    // full 16384-page slots — its last sstable is partial mid-run.
    BucketMetadataBytes output_valid_pages;
    BucketMetadataVector<uint64_t> all_sstable_ids;
    BucketMetadataVector<ChunkEntry> all_chunks;
    BucketMetadataVector<BucketMetadataBytes> all_chunk_seps;
    {
        std::vector<size_t> live;
        for (size_t p = 0; p < parts.size(); ++p) {
            if (parts[p].chunk_objects.empty() && parts[p].keys_consumed == 0) {
                // Empty partitions are removed after choosing whether the
                // entire output needs one empty physical run for its clock.
                continue;
            }
            live.push_back(p);
        }
        if (live.empty()) {
            // A run with no keys still persists its sequence frontier. No
            // record, route, or recovery witness is created for a deletion.
            live.push_back(0);
        }
        for (size_t p = 0; p < parts.size(); ++p)
            if (std::find(live.begin(), live.end(), p) == live.end())
                for (uint64_t sid : parts[p].sstable_ids) unlink_output_sstable(sid);
        uint64_t base_slot = 0;
        const std::vector<uint8_t>* prev_last = nullptr;
        for (size_t li = 0; li < live.size(); ++li) {
            PartitionOutput& part = parts[live[li]];
            const uint64_t delta_pages = part.sstable_ids.empty() ? 0 :
                (part.sstable_ids.front() - base_slot) * 16384ULL;
            for (ChunkEntry& c : part.chunk_objects) {
                c.start_page_index -= delta_pages;
                c.end_page_index -= delta_pages;
                if (c.readable_end_page_index != 0)
                    c.readable_end_page_index -= delta_pages;
                all_chunks.push_back(std::move(c));
            }
            if (prev_last != nullptr && !part.chunk_objects.empty()) {
                // Partition-boundary chunk separator: same rule as the writer's
                // in-stream separators (common prefix plus one differentiating
                // byte of the NEXT key).
                const std::vector<uint8_t>& nk = part.first_key;
                size_t diff_depth = 0;
                const size_t min_len = std::min(nk.size(), prev_last->size());
                while (diff_depth < min_len && nk[diff_depth] == (*prev_last)[diff_depth])
                    diff_depth++;
                all_chunk_seps.emplace_back(
                    nk.begin(),
                    nk.begin() + static_cast<ptrdiff_t>(std::min(diff_depth + 1, nk.size())));
            }
            for (auto& s : part.chunk_seps) all_chunk_seps.push_back(std::move(s));
            if (li + 1 < live.size()) {
                part.valid_pages.resize(part.sstable_ids.size() * (16384 / 8), 0);
            }
            output_valid_pages.insert(output_valid_pages.end(),
                                      part.valid_pages.begin(), part.valid_pages.end());
            base_slot += part.sstable_ids.size();
            all_sstable_ids.insert(all_sstable_ids.end(),
                                   part.sstable_ids.begin(), part.sstable_ids.end());
            if (!part.chunk_objects.empty()) prev_last = &part.last_key;
        }
    }
    BucketMetadata metadata;
    metadata.bucket_id = output_bucket_id;
    metadata.bucket_number = output_bucket_uint16;
    metadata.record_format = output_record_format;
    metadata.page_format = kChecksummedPageFormat;
    metadata.checksum_kind = kXxh3PageChecksum;
    metadata.file_number = output_file_number;
    metadata.record_base_seq = min_seq;
    metadata.record_max_seq = max_seq;
    metadata.point_max_seq = 0;
    metadata.range_tombstones = range_coverage;
    // Progressive snapshots retain ALL input ranges: a marker can cover keys
    // beyond the current readable frontier. Only the completed output may GC
    // markers whose older outside versions and admitted writers are excluded.
    if (range_coverage && tombstone_gc_before != 0 &&
        (whole_run_deletion || trl_map == nullptr || inline_route_transfer ||
         route_epoch_transfer || exact_route_retirement)) {
        if (range_coverage->index().MaxSequence() < tombstone_gc_before) {
            metadata.range_tombstones.reset();
        } else if (range_coverage->index().MinSequence() < tombstone_gc_before) {
            const auto status = MergeRangeTombstoneImages(
                {{&range_coverage->index(), 0}}, range_workspace_limit,
                tombstone_gc_before, &metadata.range_tombstones);
            if (!status.ok()) {
                error = std::make_error_code(std::errc::not_enough_memory);
                // Producers may already have published readable fragments.
                // Latch before route/workspace destructors, never return this
                // as permission for the caller to restart the whole merge.
                FailIoTerminal(error.value(), "compaction-range-gc");
            }
        }
    }
    for (const auto& part : parts) metadata.has_point_deletions |= part.has_point_deletions;
    for (const auto& part : parts) metadata.has_multi_versions |= part.has_multi_versions;
    for (const auto& part : parts) metadata.has_merge_operands |= part.has_merge_operands;
    for (const auto& part : parts) metadata.point_max_seq = std::max(metadata.point_max_seq, part.point_max_seq);
    metadata.prefix_length = 2;
    metadata.valid_pages_bitmap = std::move(output_valid_pages);
    metadata.sstable_ids = std::move(all_sstable_ids);
    metadata.chunks = std::move(all_chunks);
    metadata.chunk_separators = std::move(all_chunk_seps);
    commit_trace.Mark("merge-assembly");

    // Commit end-writes through the atomic writer (write-temp + fsync +
    // rename per file): the idempotent-from-memory retry unit — after a
    // failed fsync on a buffered file the kernel may have dropped the dirty
    // pages and marked them clean, so retrying the fsync alone can report
    // success without durability; rewriting the whole file cannot.
    // Environmental refusals block and retry here; the merge is not
    // committed until all three files are durably renamed in.
    {
        uint64_t attempt = 0;
        for (;;) {
            std::error_code mec;
            if (!InjectIoFailure("commit-meta") &&
                WriteRunMetaFilesAtomic(data_directory, output_bucket_id, metadata, mec))
                break;
            if (mec && IoErrnoIsBug(mec.value())) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[compaction] FATAL bug-class errno=" << mec.value()
                              << " writing commit metadata for " << output_bucket_id
                              << std::endl;
                });
                std::abort();
            }
            IoRetryBackoff("commit-meta", mec ? mec.value() : EIO, ++attempt,
                           data_directory.c_str());
        }
    }
    const auto t_f3 = std::chrono::steady_clock::now();  // assembly+end-writes
    commit_trace.Mark("merge-metadata");
    if (range_coverage && metadata.range_tombstones != range_coverage) {
        error = BucketMetadata::remove_range_sidecars(
            data_directory, output_bucket_id, metadata.range_tombstones);
        if (error) FailIoTerminal(error.value(), "compaction-obsolete-range-sidecars");
    }

    if (whole_run_deletion || destination_fold != nullptr || same_tier_coalescence ||
        (source_fusion != nullptr && source_fusion->grouped)) {
        // A fresh-value absorption also needs exact durable supersession.
        // With an exact carry, all original files survive until final commit.
        // Reopening with both output and its resident source would leave
        // equal min_seq envelopes that a later ordinary merge cannot rank.
        // Reuse the existing complete-generation recovery record, binding a
        // fresh output to itself rather than introducing a stable route ID.
        RunGeneration generation;
        generation.physical = output_bucket_uint16;
        generation.route_value = route_output_num;
        generation.min_seq = min_seq;
        generation.max_seq = max_seq;
        generation.file_number = output_file_number;
        for (size_t i = 0; i < input_bucket_ids.size(); ++i) {
            const auto& input = input_bucket_ids[i];
            const uint32_t physical = bucket_id_allocator->ParseBucketId(input);
            const auto sequence = bucket_id_allocator->GetRunSeqRange(physical);
            if (!sequence) throw std::logic_error("generation lost an owned source identity");
            generation.inputs.push_back({static_cast<uint16_t>(physical), sequence->first,
                                         sequence->second, input_metadata[i]->file_number});
        }
        // Data and complete metadata are durable first. The following marker
        // commits the binding AND this exact supersession set atomically.
        // Progressive publication may already have retired covered source
        // prefixes; their durable suffixes keep the original sequence identity.
        for (uint64_t attempt = 0;;) {
            const auto ec = SaveRunGeneration(data_directory, generation);
            if (!ec) break;
            if (IoErrnoIsBug(ec.value())) throw std::system_error(ec, "save run generation");
            IoRetryBackoff("generation-binding", ec.value(), ++attempt, data_directory.c_str());
        }
        if (const char* crash = std::getenv("AXIOM_YOUNG_FOLD_CRASH_BEFORE_REGISTRATION");
            crash != nullptr && std::strcmp(crash, "1") == 0) ::_exit(87);
    }

    // Only on success, commit in this order:
    //   1. Register the compacted run and let the caller publish its metadata — a concurrent
    //      reader always sees at least one copy of every key (output-then-inputs may briefly
    //      overlap; both hold the same data and recency picks the output).
    //   2. Delete the input runs' FILES.
    //   3. Free the input IDs (RemoveRun) LAST. Run files are named by bucket ID alone, so an
    //      ID must never re-enter the free pool while files bearing its name still exist: a
    //      concurrent flush could reuse the ID and write fresh files that step 2 would then
    //      clobber (observed as whole flush runs vanishing).
    if (!output_registered_early) {
        uint64_t attempt = 0;
        for (;;) {
            std::error_code rec2;
            if (!InjectIoFailure("register-run") &&
                bucket_id_allocator->RegisterCompactedRun(output_id, min_seq, max_seq, rec2,
                    true, stable_destination_fold ? destination_fold->stable_route_value : std::nullopt,
                    output_file_number))
                break;
            // io_error = the marker write refused (the id returns to pending,
            // so the retry re-consumes it); anything else is a lifecycle bug.
            if (rec2 && rec2 != std::errc::io_error) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: registration rejected for "
                              << output_bucket_id << ": " << rec2.message() << std::endl;
                });
                FailIoTerminal(rec2 ? rec2.value() : EIO, "compaction-registration");
            }
            IoRetryBackoff("register-run", EIO, ++attempt, data_directory.c_str());
        }
    } else {
        bucket_id_allocator->NotifyCompactedRunComplete(output_id);
    }
    release_guard.committed = true;
    if (on_output_registered)
        on_output_registered(metadata);
    // Ordinary output routes become readable exactly with their metadata.
    // Relabel mode keeps the future value hidden until the resident level
    // atomically changes identity below.
    if (trl_map != nullptr && output_value_read_guard.active) {
        // Every producer has successfully completed and joined above. An
        // inline publisher that set this flag therefore also finished its
        // unsuppression call, even though it sets the flag before that call.
        // Do not repeat its config-only layout publication and RCU grace
        // period. Empty/non-inline outputs still need the ordinary fallback;
        // failures before this success path retain the guard's cleanup.
        const bool inline_output_already_readable = inline_route_transfer &&
            inline_transfer.output_readable.load(std::memory_order_acquire);
        if (!inline_output_already_readable)
            trl_map->SetValueReadSuppressed(route_output_num, false);
        output_value_read_guard.active = false;
    }
    const auto t_f4 = std::chrono::steady_clock::now();  // register+publish
    commit_trace.Mark("merge-register-publish");

    if (whole_run_deletion) {
        const char* crash = std::getenv("AXIOM_RANGE_DELETE_CRASH_AFTER_REGISTRATION");
        if (crash && std::strcmp(crash, "1") == 0) ::_exit(88);
    }

    // Deterministic crash coverage for the extra source ownership set: the
    // complete output is durable and discoverable, but all original source
    // generations must still be independently recoverable at this boundary.
    if (source_fusion != nullptr) {
        const char* crash = std::getenv("AXIOM_CRASH_AFTER_UPPER_FUSION_SEAL");
        if (crash != nullptr && std::strcmp(crash, "1") == 0) ::_exit(88);
    }
    // The fresh destination generation is durable and published; no input
    // marker or witness has retired. Reopen must preserve newer overwrite
    // values even though both physical generations of this level survive.
    if (destination_fold != nullptr || same_tier_coalescence) {
        const char* crash = std::getenv(
            "AXIOM_PRETERMINAL_FOLD_CRASH_AFTER_OUTPUT_REGISTRATION");
        if (crash != nullptr && std::strcmp(crash, "1") == 0) ::_exit(88);
    }

    if (whole_run_deletion) {
        // Complete empty output and its exact supersession binding are durable
        // and visible. The existing claims exclude writes into these levels;
        // old readers retain their range image and file leases until quiesce.
        // Population verification ensures this reset cannot hide a foreign
        // route. No per-key provenance or persistence-only .trl read is needed.
        uint64_t retired = 0;
        for (const auto& [level, expected] : whole_run_levels) {
            auto freeze = trl_map->AcquireSweepWidthFreeze();
            if (trl_map->GetLevelPackedEntryCount(level) != expected)
                throw std::logic_error("whole-run deletion lost exclusive route ownership");
            trl_map->ResetLevelSlot(level);
            if (trl_map->GetLevelPackedEntryCount(level) != 0)
                throw std::logic_error("whole-run route retirement left entries");
            retired += expected;
        }
        g_range_whole_jobs.fetch_add(1, std::memory_order_relaxed);
        g_range_whole_runs.fetch_add(disk_input_count, std::memory_order_relaxed);
        g_range_skipped_pages.fetch_add(whole_run_pages, std::memory_order_relaxed);
        g_range_boundary_records.fetch_add(whole_run_boundary_records, std::memory_order_relaxed);
        g_range_retired_routes.fetch_add(retired, std::memory_order_relaxed);
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] range-whole-run-deletion out=" << output_bucket_id
                      << " runs=" << disk_input_count << " merge-pages-skipped=" << whole_run_pages
                      << " boundary-records=" << whole_run_boundary_records
                      << " routes-retired=" << retired << '\n';
        });
    }

    if (exact_route_retirement) {
        if (current_io_retry_context != nullptr)
            current_io_retry_context->NotifyForTesting("compaction-provenance-ready");
        const auto transfer_profile_start = std::chrono::steady_clock::now();
        double transfer_output_read_sec = 0.0;
        double transfer_insert_sec = 0.0;
        double transfer_source_read_sec = 0.0;
        double transfer_group_sec = 0.0;
        double transfer_remove_sec = 0.0;
        double transfer_release_sec = 0.0;
        auto elapsed_sec = [](std::chrono::steady_clock::time_point begin,
                              std::chrono::steady_clock::time_point end) {
            return std::chrono::duration<double>(end - begin).count();
        };
        // A removal is lookahead-lossy, so a key-range partition is not a safe
        // retirement frontier: hashes from two key ranges can alias. The merge
        // body has already emitted both sides into high-hash buckets. Once the
        // destination routes for one alias-closed domain are all installed,
        // that domain's exact source provenance may retire without waiting for
        // the rest of the database.
        // Six hash-prefix bits produce 64 alias-closed ownership domains.  At
        // the observed 38M-route upper-tier fold that is ~600K routes/domain:
        // small enough to publish/retire progressively, but large enough that
        // every affected chunk is normally repacked only once.  Arbitrarily
        // slicing a four-bit domain into 64K batches revisited the same chunks
        // and measured 35.73s versus 12.30s for the prior transfer.
        uint64_t expected_outputs = 0;
        uint64_t expected_sources = 0;
        for (const PartitionOutput& part : parts) {
            expected_outputs += part.output_hash_count;
            const uint64_t part_sources = std::accumulate(
                part.source_hash_counts.begin(), part.source_hash_counts.end(),
                uint64_t{0});
            const uint64_t domain_outputs = std::accumulate(
                part.output_domain_counts.begin(), part.output_domain_counts.end(),
                uint64_t{0});
            const uint64_t domain_sources = std::accumulate(
                part.source_domain_counts.begin(), part.source_domain_counts.end(),
                uint64_t{0});
            if (domain_outputs != part.output_hash_count ||
                domain_sources != part_sources) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: direct-domain provenance count mismatch"
                              << " output=" << domain_outputs << "/"
                              << part.output_hash_count << " source="
                              << domain_sources << "/" << part_sources << std::endl;
                });
                std::abort();
            }
            expected_sources += part_sources;
        }
        const auto transfer_domains_begin = std::chrono::steady_clock::now();

        std::vector<uint16_t> source_values;
        for (size_t i = 0; i < flip_inputs.size(); ++i) {
            bool present = false;
            for (const PartitionOutput& part : parts)
                present = present || (i < part.source_hash_counts.size() &&
                                      part.source_hash_counts[i] != 0);
            if (present && std::find(source_values.begin(), source_values.end(),
                                     flip_inputs[i]) == source_values.end())
                source_values.push_back(flip_inputs[i]);
        }
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-transfer sources " << output_bucket_id
                      << " values=[";
            for (uint16_t value : source_values) {
                uint64_t count = 0;
                for (const PartitionOutput& part : parts)
                    for (size_t i = 0; i < flip_inputs.size(); ++i)
                        if (flip_inputs[i] == value && i < part.source_hash_counts.size())
                            count += part.source_hash_counts[i];
                log << " " << value << ":n=" << count
                          << ",w=" << static_cast<unsigned>(
                                 trl_map->GetValueWidth(value));
            }
            log << " ]" << std::endl;
        });
        uint64_t inserted = 0;
        uint64_t replayed = 0;
        auto width_freeze = trl_map->AcquireSweepWidthFreeze();
        struct TransferMemorySample {
            uint64_t bytes = 0;
            uint64_t entries = 0;
            uint64_t accounting_entries = 0;
            uint64_t duplicate_entries = 0;
            uint64_t retiring_entries = 0;
            uint64_t buffer_used_bytes = 0;
            uint64_t buffer_cap_bytes = 0;
            uint64_t table_bytes = 0;
            uint64_t empty_table_bytes = 0;
            uint64_t seg_slack_bytes = 0;
            uint64_t lock_bytes = 0;
            double bpe = 0.0;
            size_t domain = 0;
            const char* phase = "none";
            std::string levels;
        } transfer_byte_peak, transfer_bpe_worst;
        uint64_t transfer_memory_samples = 0;
        uint64_t transfer_memory_dirty_samples = 0;
        auto capture_transfer_memory = [&](const char* phase, size_t domain) {
            trl_map->Diagnostics().Prepare(LogLevel::Info, [&] {
                const auto mb = trl_map->GetMemoryBreakdown();
                ++transfer_memory_samples;
                if (mb.mig_flips_walk != 0) {
                    ++transfer_memory_dirty_samples;
                    return;
                }
                const uint64_t accounting_entries =
                    mb.entries > mb.duplicate_entries
                        ? mb.entries - mb.duplicate_entries : 0;
                if (accounting_entries == 0) return;
                const uint64_t bytes = mb.buffer_cap_bytes + mb.table_bytes +
                                       mb.seg_slack_bytes + mb.lock_bytes;
                const double bpe = 8.0 * static_cast<double>(bytes) /
                                   static_cast<double>(accounting_entries);
                TransferMemorySample sample;
                sample.bytes = bytes;
                sample.entries = mb.entries;
                sample.accounting_entries = accounting_entries;
                sample.duplicate_entries = mb.duplicate_entries;
                sample.retiring_entries = mb.retiring_entries;
                sample.buffer_used_bytes = mb.buffer_used_bytes;
                sample.buffer_cap_bytes = mb.buffer_cap_bytes;
                sample.table_bytes = mb.table_bytes;
                sample.empty_table_bytes = mb.empty_table_bytes;
                sample.seg_slack_bytes = mb.seg_slack_bytes;
                sample.lock_bytes = mb.lock_bytes;
                sample.bpe = bpe;
                sample.domain = domain;
                sample.phase = phase;
                const auto layout = trl_map->GetLevelLayout();
                std::ostringstream level_detail;
                level_detail.exceptions(std::ios::badbit | std::ios::failbit);
                for (size_t li = 0; li < mb.levels.size() && li < layout.size(); ++li) {
                    const auto& ml = mb.levels[li];
                    const auto& ll = layout[li];
                    if (ml.entries == 0 && ml.attached_chunks == 0) continue;
                    const uint64_t level_bytes = ml.cap_entry_bytes + ml.table_bytes;
                    const double level_bpe = ml.entries == 0 ? 0.0
                        : 8.0 * static_cast<double>(level_bytes) /
                              static_cast<double>(ml.entries);
                    level_detail << " L" << li
                                 << ":n=" << ml.entries
                                 << ",bsp=" << static_cast<unsigned>(ll.cfg.bitSpacePower)
                                 << ",la=" << static_cast<unsigned>(ll.cfg.lookaheadBits)
                                 << ",vb=" << static_cast<unsigned>(ll.cfg.valueBits)
                                 << ",w=" << static_cast<unsigned>(ll.minValueWidth)
                                 << "-" << static_cast<unsigned>(ll.maxValueWidth)
                                 << ",packed=" << ll.bitsPerEntry
                                 << ",used=" << ml.used_entry_bytes
                                 << ",cap=" << ml.cap_entry_bytes
                                 << ",table=" << ml.table_bytes
                                 << ",chunks=" << ml.attached_chunks << "/"
                                 << ml.nominal_chunks
                                 << ",bpe=" << std::fixed << std::setprecision(3)
                                 << level_bpe
                                 << ",retiring=" << (ml.retiring ? 1 : 0);
                }
                sample.levels = level_detail.str();
                if (bytes > transfer_byte_peak.bytes) transfer_byte_peak = sample;
                if (bpe > transfer_bpe_worst.bpe) transfer_bpe_worst = sample;
            });
        };
        const unsigned domain_bits = std::min<unsigned>(
            kTransferBucketBits,
            trl_map->MinChunkPrefixBitsWidthFrozen(source_values));
        const size_t domain_count = size_t{1} << domain_bits;
        const size_t buckets_per_domain = kTransferBuckets / domain_count;
        // The domain, not an arbitrary record count, is the correctness and
        // scheduling quantum.  Keep the fallback buffer large enough to cover
        // a normally distributed domain in one chunk-grouped pass; only an
        // unusually skewed domain is subdivided.
        constexpr size_t kTransferBatch = 1u << 20;
        MmapLargeVector<uint64_t> output_batch(
            kTransferBatch,
            MmapLargeAllocator<uint64_t>("axiom-compaction-work"));
        std::vector<std::vector<uint64_t>> hashes_by_value(source_values.size());
        if (source_values.empty() && expected_sources != 0) std::abort();
        std::vector<int16_t> source_value_index(size_t{1} << 16, int16_t{-1});
        for (size_t i = 0; i < source_values.size(); ++i)
            source_value_index[source_values[i]] = static_cast<int16_t>(i);
        for (auto& hashes : hashes_by_value)
            hashes.reserve(kTransferBatch / std::max<size_t>(1, source_values.size()) + 1);
        MmapLargeVector<TransferSourceRecord> source_batch(
            kTransferBatch,
            MmapLargeAllocator<TransferSourceRecord>(
                "axiom-compaction-work"));
        DirectScratchBlock output_read_block(kRouteScratchDirectAlignment);
        DirectScratchBlock source_read_block(kRouteScratchDirectAlignment);
        auto read_provenance_block = [&](int fd, DirectScratchBlock& block,
                                         size_t record_bytes, uint64_t left,
                                         const char* what) {
            ReadDirectScratchExact(fd, block, block.size(), what);
            RouteScratchBlockHeader header;
            std::memcpy(&header, block.data(), sizeof(header));
            const size_t capacity = DirectScratchRecordCapacity(
                block.size(), record_bytes);
            if (header.magic != kProvenanceScratchBlockMagic ||
                header.version != kRouteScratchBlockVersion ||
                header.record_bytes != record_bytes ||
                header.capacity != capacity || header.count == 0 ||
                header.count > capacity || header.count > left) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: invalid direct " << what
                              << " scratch block" << std::endl;
                });
                FailIoTerminal(EILSEQ, "compaction-provenance-block");
            }
            return static_cast<size_t>(header.count);
        };
        capture_transfer_memory("begin", 0);
        for (size_t domain = 0; domain < domain_count; ++domain) {
            const size_t first_bucket = domain * buckets_per_domain;
            const size_t last_bucket = first_bucket + buckets_per_domain;
            // Publish complete replacement coverage for this alias-closed
            // domain before retiring even one source route from it.
            size_t output_fill = 0;
            uint64_t domain_duplicate_entries = 0;
            auto publish_output_batch = [&]() {
                if (output_fill == 0) return;
                const size_t publishing = output_fill;
                const auto insert_begin = std::chrono::steady_clock::now();
                trl_map->PutHashBatchWidthFrozen(output_batch.data(), output_fill,
                                                 route_output_num);
                transfer_insert_sec += elapsed_sec(
                    insert_begin, std::chrono::steady_clock::now());
                inserted += publishing;
                // Until this alias-closed domain's sources retire, each newly
                // installed output route is a transient replacement copy. Keep
                // the physical bytes in the numerator but exclude the copy from
                // the accounting denominator used by segpeak/segworst.
                trl_map->AdjustTransientDuplicateEntries(
                    static_cast<int64_t>(publishing));
                domain_duplicate_entries += publishing;
                output_fill = 0;
                std::this_thread::yield();
            };
            for (size_t b = first_bucket; b < last_bucket; ++b) {
                for (const PartitionOutput& part : parts) {
                    const std::string& path = part.output_domain_paths[b];
                    int fd = axiom::storage::open(path.c_str(),
                                  O_RDONLY | O_DIRECT | O_CLOEXEC);
                    if (fd < 0) {
                        const int failure = errno ? errno : EIO;
                        FailIoTerminal(failure == ENOENT ? EILSEQ : failure, "compaction-output-provenance-open");
                    }
                    detail::StorageFdGuard provenance_owner(fd);
                    uint64_t left = part.output_domain_counts[b];
                    while (left != 0) {
                        const auto read_begin = std::chrono::steady_clock::now();
                        const size_t n = read_provenance_block(
                            fd, output_read_block, sizeof(uint64_t), left,
                            "transfer-domain output");
                        transfer_output_read_sec += elapsed_sec(
                            read_begin, std::chrono::steady_clock::now());
                        if (n > output_batch.size() - output_fill)
                            publish_output_batch();
                        std::memcpy(
                            output_batch.data() + output_fill,
                            output_read_block.data() +
                                sizeof(RouteScratchBlockHeader),
                            n * sizeof(uint64_t));
                        output_fill += n;
                        left -= n;
                    }
                    axiom::storage::close(std::exchange(fd, -1));
                    axiom::storage::unlink(path.c_str());
                }
            }
            publish_output_batch();
            // This is the route-coexistence boundary: complete destination
            // coverage is resident while every source route in the domain is
            // still present. A periodic sampler can miss it, so measure it
            // synchronously before retirement begins.
            capture_transfer_memory("post-insert", domain);

            size_t source_fill = 0;
            auto retire_source_batch = [&]() {
                if (source_fill == 0) return;
                const auto group_begin = std::chrono::steady_clock::now();
                for (auto& hashes : hashes_by_value) hashes.clear();
                for (size_t i = 0; i < source_fill; ++i) {
                    const int16_t index = source_value_index[source_batch[i].value];
                    if (index < 0) std::abort();
                    hashes_by_value[static_cast<size_t>(index)].push_back(
                        source_batch[i].hash);
                }
                transfer_group_sec += elapsed_sec(
                    group_begin, std::chrono::steady_clock::now());
                const auto remove_begin = std::chrono::steady_clock::now();
                trl_map->RemoveRoutesByHashBatchesIncremental(
                    hashes_by_value, source_values);
                transfer_remove_sec += elapsed_sec(
                    remove_begin, std::chrono::steady_clock::now());
                replayed += source_fill;
                source_fill = 0;
                std::this_thread::yield();
            };
            for (size_t b = first_bucket; b < last_bucket; ++b) {
                for (const PartitionOutput& part : parts) {
                    const std::string& path = part.source_domain_paths[b];
                    int fd = axiom::storage::open(path.c_str(),
                                  O_RDONLY | O_DIRECT | O_CLOEXEC);
                    if (fd < 0) {
                        const int failure = errno ? errno : EIO;
                        FailIoTerminal(failure == ENOENT ? EILSEQ : failure, "compaction-source-provenance-open");
                    }
                    detail::StorageFdGuard provenance_owner(fd);
                    uint64_t left = part.source_domain_counts[b];
                    while (left != 0) {
                        const auto read_begin = std::chrono::steady_clock::now();
                        const size_t n = read_provenance_block(
                            fd, source_read_block,
                            sizeof(TransferSourceRecord), left,
                            "transfer-domain source");
                        transfer_source_read_sec += elapsed_sec(
                            read_begin, std::chrono::steady_clock::now());
                        if (n > source_batch.size() - source_fill)
                            retire_source_batch();
                        std::memcpy(
                            source_batch.data() + source_fill,
                            source_read_block.data() +
                                sizeof(RouteScratchBlockHeader),
                            n * sizeof(TransferSourceRecord));
                        source_fill += n;
                        left -= n;
                    }
                    axiom::storage::close(std::exchange(fd, -1));
                    axiom::storage::unlink(path.c_str());
                }
            }
            retire_source_batch();
            trl_map->AdjustTransientDuplicateEntries(
                -static_cast<int64_t>(domain_duplicate_entries));
            // Removal can leave empty buffers/skeletons resident until the
            // release immediately below. Capture that real transient too.
            capture_transfer_memory("post-remove", domain);
            // Lazy materialisation prevents never-written segments, but this
            // exact retirement pass creates empty segments as each alias-closed
            // hash domain drains. Do not retain those skeletons until the whole
            // source level reaches zero.
            const auto release_begin = std::chrono::steady_clock::now();
            if (consumed_level_idx >= 0)
                trl_map->ReleaseEmptySegmentsInLevel(
                    static_cast<uint32_t>(consumed_level_idx));
            if (consumed_level_idx2 >= 0 && consumed_level_idx2 != consumed_level_idx)
                trl_map->ReleaseEmptySegmentsInLevel(
                    static_cast<uint32_t>(consumed_level_idx2));
            transfer_release_sec += elapsed_sec(
                release_begin, std::chrono::steady_clock::now());
            // Domain publication is a complete correctness boundary: all
            // replacement routes in this alias-closed domain are visible and
            // all exact source routes are retired.  Yield here so unrelated
            // foreground and progressive work can run before the next domain.
            std::this_thread::yield();

            // Shutdown is a terminal operation: after all client threads have
            // left there is no value in forcing it to finish a many-second
            // transfer merely because registration happened first.  This is
            // the exact route protocol's rollback point.  The just-completed
            // alias domain is internally consistent, every input SST/.trl is
            // still durable and published, and no input marker has retired.
            // Remove the transient output and let reopen rebuild the route map
            // exclusively from the intact source witnesses.  Do not offer
            // this path to inline/seal-frontier compactions: those can mutate
            // authoritative routes during the merge body and need a different
            // persisted transaction protocol.
            if (should_cancel && should_cancel() &&
                !progressive_source_committed) {
                for (const PartitionOutput& part : parts)
                    for (size_t b = 0; b < kTransferBuckets; ++b) {
                        axiom::storage::unlink(part.output_domain_paths[b].c_str());
                        axiom::storage::unlink(part.source_domain_paths[b].c_str());
                    }
                // Capture the published physical owner before withdrawing
                // metadata. A preleased reader may still need this output.
                const auto canceled_image = input_metadata_lookup
                    ? input_metadata_lookup(output_bucket_id) : nullptr;
                if (on_output_rollback) on_output_rollback(metadata);
                auto remove_output_artifact = [&](const std::string& path) {
                    RemoveCompactionArtifact(path, "compaction-rollback-artifact");
                };
                auto sync_output_directory = [&]() {
                    int dir_fd = detail::OpenFlushFile(data_directory,
                        O_RDONLY | O_DIRECTORY | O_CLOEXEC, "rollback-directory-open");
                    detail::StorageFdGuard directory_owner(dir_fd);
                    detail::SyncUnreplayableFile(dir_fd, "rollback-directory-fsync");
                    detail::CloseUnreplayableFile(dir_fd, "rollback-directory-close");
                };
                // Invalidate discoverability first.  If the process dies in
                // the middle of rollback, allocator recovery treats a marker
                // without vpmeta as an orphan and never publishes this output.
                remove_output_artifact(
                    data_directory + "/" + output_bucket_id + ".vpmeta");
                remove_output_artifact(
                    data_directory + "/" + output_bucket_id + ".rmeta");
                remove_output_artifact(
                    data_directory + "/" + output_bucket_id + ".rmanifest");
                // Persist the invalidation before removing data files. Without
                // this ordering a power loss could resurrect vpmeta while some
                // SST unlinks survive, publishing a torn output on recovery.
                sync_output_directory();
                if (std::error_code fragment_ec =
                        BucketMetadata::remove_runmeta_fragments(
                            data_directory, output_bucket_id);
                    fragment_ec) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                        log << "[tiering] FATAL: cannot remove canceled-output "
                                     "metadata fragments: "
                                  << fragment_ec.message() << std::endl;
                    });
                    FailIoTerminal(fragment_ec.value(), "compaction-rollback-fragments");
                }
                for (uint64_t sid : metadata.sstable_ids) {
                    const std::string sst_path = SstablePath(data_directory, output_bucket_id,
                                                             sid, output_file_number);
                    RetireSstAndTrl(sst_path,
                        canceled_image ? canceled_image->physical_files : nullptr);
                }
                if (range_coverage) {
                    if (auto ec = BucketMetadata::remove_range_sidecars(
                            data_directory, output_bucket_id)) {
                        axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                            log << "[tiering] FATAL: canceled range-sidecar cleanup failed: "
                                      << ec.message() << std::endl;
                        });
                        FailIoTerminal(ec.value(), "compaction-rollback-ranges");
                    }
                }
                remove_output_artifact(
                    data_directory + "/" + output_bucket_id + ".bmeta");
                remove_output_artifact(
                    data_directory + "/" + output_bucket_id + ".csmeta");
                std::error_code remove_ec;
                if (!bucket_id_allocator->RemoveRun(output_id, remove_ec) || remove_ec) {
                    axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                        log << "[tiering] FATAL: cannot roll back canceled output "
                                  << output_bucket_id << ": " << remove_ec.message()
                                  << std::endl;
                    });
                    FailIoTerminal(remove_ec ? remove_ec.value() : EIO, "compaction-rollback-registry");
                }
                sync_output_directory();
                error = std::make_error_code(std::errc::operation_canceled);
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                    log << "[tiering] canceled exact transfer at durable domain "
                              << (domain + 1) << "/" << domain_count
                              << "; rolled back " << output_bucket_id
                              << ", retained " << input_bucket_ids.size()
                              << " source runs" << std::endl;
                });
                return std::nullopt;
            }
        }
        const auto transfer_domains_done = std::chrono::steady_clock::now();
        const double transfer_domain_accounted =
            transfer_output_read_sec + transfer_insert_sec +
            transfer_source_read_sec + transfer_group_sec +
            transfer_remove_sec + transfer_release_sec;
        const double transfer_domain_wall = elapsed_sec(
            transfer_domains_begin, transfer_domains_done);
        auto print_transfer_memory_sample = [&](std::ostream& out, const char* label,
                                                const TransferMemorySample& sample) {
            out << " " << label << "-bytes=" << sample.bytes
                      << " " << label << "-entries=" << sample.entries
                      << " " << label << "-accounting-entries="
                      << sample.accounting_entries
                      << " " << label << "-duplicate-entries="
                      << sample.duplicate_entries
                      << " " << label << "-retiring-entries="
                      << sample.retiring_entries
                      << " " << label << "-buffer-used-bytes="
                      << sample.buffer_used_bytes
                      << " " << label << "-buffer-cap-bytes="
                      << sample.buffer_cap_bytes
                      << " " << label << "-table-bytes="
                      << sample.table_bytes
                      << " " << label << "-empty-table-bytes="
                      << sample.empty_table_bytes
                      << " " << label << "-segment-slack-bytes="
                      << sample.seg_slack_bytes
                      << " " << label << "-lock-bytes="
                      << sample.lock_bytes
                      << " " << label << "-bpe=" << sample.bpe
                      << " " << label << "-phase=" << sample.phase
                      << " " << label << "-domain=" << sample.domain
                      << " " << label << "-levels=[" << sample.levels << " ]";
        };
        // Keep each record's format flags local while concurrent workers log.
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-transfer-memory " << output_bucket_id
                      << std::fixed << std::setprecision(3)
                      << " samples=" << transfer_memory_samples
                      << " dirty-samples=" << transfer_memory_dirty_samples
                      << " fences-included=0";
            print_transfer_memory_sample(log, "byte-peak", transfer_byte_peak);
            print_transfer_memory_sample(log, "bpe-worst", transfer_bpe_worst);
            log << '\n';
        });
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-transfer profile " << output_bucket_id
                      << std::fixed << std::setprecision(3)
                      << " direct-domain-spill=1"
                      << " setup=" << elapsed_sec(transfer_profile_start,
                                                    transfer_domains_begin)
                      << " output-read=" << transfer_output_read_sec
                      << " insert=" << transfer_insert_sec
                      << " source-read=" << transfer_source_read_sec
                      << " group=" << transfer_group_sec
                      << " remove=" << transfer_remove_sec
                      << " release=" << transfer_release_sec
                      << " domain-other="
                      << std::max(0.0, transfer_domain_wall - transfer_domain_accounted)
                      << " total=" << elapsed_sec(transfer_profile_start,
                                                     transfer_domains_done)
                      << " output-records=" << expected_outputs
                      << " source-records=" << expected_sources << '\n';
        });
        if (inserted != expected_outputs || replayed != expected_sources) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: route-transfer provenance count mismatch"
                          << " inserted=" << inserted << "/" << expected_outputs
                          << " retired=" << replayed << "/" << expected_sources << std::endl;
            });
            std::abort();
        }
        // A recovered bottom fold can have two PHYSICAL bottom fragments.
        // Both sources and the destination deliberately share the one stable
        // logical route value.  Its post-transfer population is therefore the
        // newly published output and must NOT be required to reach zero.  Only
        // values whose ownership actually ends at this commit are terminally
        // empty.  (The provenance pass above still includes the stable value:
        // insert-output-before-remove-source preserves its exact net
        // multiplicity within every alias-closed domain.)
        std::vector<uint16_t> terminal_source_values = source_values;
        if (bottom_route_transfer) {
            terminal_source_values.erase(
                std::remove(terminal_source_values.begin(),
                            terminal_source_values.end(), route_output_num),
                terminal_source_values.end());
        }
        uint64_t remaining = upper_route_transfer
            ? trl_map->GetLevelPackedEntryCount(static_cast<size_t>(consumed_level_idx))
            : trl_map->CountPackedEntriesForValuesWidthFrozen(
                  terminal_source_values);
        if (upper_route_transfer && remaining != 0) {
            // Hash/fingerprint retirement is deliberately lossy: two physical
            // source routes with the same (slot, witnessed-lookahead, value)
            // are anonymous multiplicity. The provenance sweep normally
            // consumes that multiplicity exactly, but it is not a sound
            // terminal ownership proof. At this point the complete output is
            // registered and every bucket represented by this source level is
            // consumed. Verify that the tail contains ONLY those source
            // values, then perform the level's exact ownership transition.
            // A foreign value still aborts; we never clear concurrent work.
            const uint64_t source_tail =
                trl_map->CountPackedEntriesForValuesWidthFrozen(source_values);
            if (source_tail != remaining) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: consumed upper level contains "
                              << (remaining - source_tail)
                              << " foreign routes at exact-retirement commit: level="
                              << consumed_level_idx << " total-tail=" << remaining
                              << " source-tail=" << source_tail << std::endl;
                });
                std::abort();
            }
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] exact-retirement terminal source tail="
                          << source_tail << " level=" << consumed_level_idx
                          << " (verified source values only)" << std::endl;
            });
            trl_map->ResetLevelSlot(static_cast<uint32_t>(consumed_level_idx));
            remaining = trl_map->GetLevelPackedEntryCount(
                static_cast<size_t>(consumed_level_idx));
        }
        if (remaining != 0) {
            LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: exact source retirement left " << remaining
                          << (upper_route_transfer ? " routes in consumed level "
                                                   : " routes for retired source values in level ")
                          << consumed_level_idx
                          << " expected-sources=" << expected_sources
                          << " replayed=" << replayed
                          << " expected-outputs=" << expected_outputs
                          << " inserted=" << inserted
                          << " domains=" << domain_count << " per-value=[";
                for (uint16_t value : source_values) {
                    uint64_t count = 0;
                    for (const PartitionOutput& part : parts)
                        for (size_t i = 0; i < flip_inputs.size(); ++i)
                            if (flip_inputs[i] == value && i < part.source_hash_counts.size())
                                count += part.source_hash_counts[i];
                    log << " " << value << ":" << count;
                }
                log << " ]" << std::endl;
            });
            std::abort();
        }
        axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] exact-route-retirement committed source-level="
                      << consumed_level_idx << " retired=" << replayed
                      << " inserted=" << inserted << " domains=" << domain_count
                      << std::endl;
        });
    }

    // Every emitted physical KV installed exactly one output route during the
    // merge body. External epochs have already retired each source hash domain
    // after that domain's complete durable output became readable; the checks
    // here prove the terminal transition. Inline transfers retain their source
    // through complete output registration and still use one terminal reset.
    if (whole_source_level_retirement) {
        const uint64_t source_routes = route_epoch_transfer
            ? bottom_epoch_transfer.source_routes.load(
                  std::memory_order_relaxed)
            : inline_transfer.source_routes.load(std::memory_order_relaxed);
        const uint64_t reused_routes = route_epoch_transfer
            ? bottom_epoch_transfer.reused_routes.load(
                  std::memory_order_relaxed)
            : inline_transfer.reused_routes.load(std::memory_order_relaxed);
        const uint64_t removed_routes = route_epoch_transfer
            ? bottom_epoch_transfer.removed_routes.load(
                  std::memory_order_relaxed)
            : inline_transfer.removed_routes.load(std::memory_order_relaxed);
        const uint64_t deferred_routes = route_epoch_transfer
            ? bottom_epoch_transfer.deferred_routes.load(
                  std::memory_order_relaxed)
            : inline_transfer.deferred_routes.load(std::memory_order_relaxed);
        const uint64_t inserted_routes = route_epoch_transfer
            ? bottom_epoch_transfer.inserted_routes.load(
                  std::memory_order_relaxed)
            : inline_transfer.inserted_routes.load(std::memory_order_relaxed);
        if (reused_routes > source_routes ||
            deferred_routes > source_routes - reused_routes ||
            removed_routes !=
                source_routes - reused_routes - deferred_routes) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: bulk source accounting mismatch"
                          << " source=" << source_routes
                          << " reused=" << reused_routes
                          << " removed=" << removed_routes
                          << " deferred=" << deferred_routes << std::endl;
            });
            std::abort();
        }
        if (route_epoch_transfer) {
            const uint64_t retired_routes =
                bottom_epoch_transfer.retired_routes.load(
                    std::memory_order_relaxed);
            const uint64_t retired_domains =
                bottom_epoch_transfer.retired_domains.load(
                    std::memory_order_relaxed);
            const uint64_t remaining = trl_map->GetLevelPackedEntryCount(
                static_cast<uint32_t>(consumed_level_idx));
            if (retired_routes != deferred_routes || remaining != 0 ||
                retired_domains !=
                    bottom_epoch_transfer.retirement_domain_count) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log
                        << "[tiering] FATAL: source-domain retirement incomplete"
                        << " level=" << consumed_level_idx
                        << " retired=" << retired_routes << "/"
                        << deferred_routes
                        << " domains=" << retired_domains << "/"
                        << bottom_epoch_transfer.retirement_domain_count
                        << " remaining=" << remaining << std::endl;
                });
                std::abort();
            }
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log
                    << "[tiering] source-domain-retirement committed level="
                    << consumed_level_idx << " retired=" << retired_routes
                    << " destination=" << inserted_routes
                    << " domains=" << retired_domains << std::endl;
            });
        } else {
            const auto bulk_begin = std::chrono::steady_clock::now();
            const uint64_t retired =
                trl_map->RetirePublishedRouteSourceLevel(
                    static_cast<uint32_t>(consumed_level_idx),
                    deferred_routes, inserted_routes);
            const double bulk_seconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - bulk_begin).count();
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log
                    << "[tiering] bulk-source-retirement committed level="
                    << consumed_level_idx << " retired=" << retired
                    << " destination=" << inserted_routes
                    << " reset=" << bulk_seconds << "s" << std::endl;
            });
        }
    } else if (streaming_route_transfer) {
        const uint64_t source = inline_transfer.source_routes.load();
        const uint64_t reused = inline_transfer.reused_routes.load();
        const uint64_t removed = inline_transfer.removed_routes.load();
        uint64_t remaining = 0;
        for (uint32_t level : consumed_source_levels) {
            const uint64_t count = trl_map->GetLevelPackedEntryCount(level);
            if (count > UINT64_MAX - remaining) std::abort();
            remaining += count;
        }
        if (same_tier_coalescence) {
            // Preflight owns EVERY old value in this level. Each exact source
            // contributor is removed once, and each output record inserted
            // once, before completion. Prove conservation with those already-
            // maintained counts: do not add a full packed-map verification
            // scan or reset a level that now owns the output.
            const uint64_t inserted = inline_transfer.inserted_routes.load();
            uint64_t output_records = 0;
            // Producer-counted output routes, independent of the mutation
            // workers' inserted count. Resident-overlap counters are disabled
            // for a same-tier cohort and would incorrectly report zero here.
            for (const auto& part : parts) output_records += part.keys_flipped;
            if (source != upper_source_routes || reused != 0 || inserted != output_records ||
                remaining != inserted) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: same-tier route conservation failed source=" << source
                              << " initial=" << upper_source_routes << " inserted=" << inserted
                              << " output=" << output_records << " remaining=" << remaining << '\n';
                });
                std::abort();
            }
            remaining = 0; // Only the verified output remains, not old inputs.
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] same-tier route conservation out=" << output_bucket_id
                          << " source=" << source << " removed=" << removed << " output=" << inserted
                          << " level-preserved=1\n";
            });
        }
        if (remaining != 0 || reused > source || removed != source - reused ||
            inline_transfer.deferred_routes.load() != 0) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: streaming source conservation failed"
                          << " remaining=" << remaining << " source=" << source
                          << " reused=" << reused << " removed=" << removed << '\n';
            });
            std::abort();
        }
        if (destination_fold != nullptr) {
            auto width_freeze = trl_map->AcquireSweepWidthFreeze();
            const uint64_t resident_remaining =
                trl_map->CountPackedEntriesForValuesWidthFrozen(
                    {stable_destination_fold ? route_output_num :
                        static_cast<uint16_t>(bucket_id_allocator->RouteValue(destination_fold->resident_value))});
            uint64_t expected_resident = 0;
            if (stable_destination_fold)
                for (const auto& part : parts)
                    expected_resident += part.keys_seen_for_overlap -
                        part.tombstones_dropped - part.range_keys_dropped;
            if (resident_remaining != expected_resident) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: destination-fold resident retirement incomplete"
                              << " resident=" << destination_fold->resident_value
                              << " output=" << route_output_num
                              << " remaining=" << resident_remaining
                              << " expected=" << expected_resident << '\n';
                });
                std::abort();
            }
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] destination-fold route conservation out="
                          << output_bucket_id
                          << " resident=" << destination_fold->resident_value
                          << " source=" << source << " removed=" << removed
                          << " resident-remaining=" << resident_remaining
                          << " stable-value=" << stable_destination_fold
                          << " destination-level-preserved=1\n";
            });
        }
        // Only the empty skeleton remains. Never use reset to hide a missing
        // provenance retirement; conservation is proved before this call.
        if (!same_tier_coalescence)
            for (uint32_t level : consumed_source_levels)
                trl_map->ResetLevelSlot(level);
    } else if (upper_route_transfer && !exact_route_retirement) {
        trl_map->ResetLevelSlot(static_cast<uint32_t>(consumed_level_idx));
    } else if (bottom_route_transfer && !exact_route_retirement) {
        // The resident bottom already contributes exactly one route for each
        // resident output key. During the merge body we inserted exactly one
        // route for each output key absent from that resident. The complete
        // output is now published, so every route in the consumed upper level
        // is redundant and the whole source slot can retire atomically.
        trl_map->ResetLevelSlot(static_cast<uint32_t>(consumed_level_idx));
    }
    const auto t_route_transfer_done = std::chrono::steady_clock::now();

    // Route-flip sweep: NOW that the output is registered and readable, move
    // every merged key's route from the inputs to the output — then (and only
    // then) delete the input files. Ordering gives Rocks-grade atomicity for
    // readers: at every instant, every route points at readable on-disk data
    // (before/during the sweep: inputs; per-key mid-flip: superset of both,
    // insert-before-remove; after: output). Streamed one output sstable's
    // segment at a time (bounded memory); removes run against the FULL input
    // list — sound because the merge consumed the inputs entirely (see
    // TRLMap::CompactHash).
    if (trl_map != nullptr) {
        // Routes were flipped INLINE during the body (MergePartition's
        // flush_seg_hashes, per 65k batch, insert-before-remove) -- the
        // offline sweep below is retired. Log in the established format so
        // downstream tooling keeps parsing; insert time is 0 by construction
        // (it rode the body's IO wait).
        uint64_t flipped = 0;
        uint64_t ov = 0, ovseen = 0;
        for (const PartitionOutput& p : parts) {
            flipped += p.keys_flipped;
            ov += p.keys_overlap_resident;
            ovseen += p.keys_seen_for_overlap;
        }
        if (ovseen > 0) {
            // ESTIMATOR A result: exact overlap this merge saw. n_out/(n_res+n_batch) is the
            // ratio the NEXT birth should have used.
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[gb-overlap] exact: out=" << ovseen << " from_resident=" << ov
                          << " overlap_frac=" << (double)ov / (double)ovseen << std::endl;
            });
        }
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] route-flip sweep: " << output_bucket_id << " keys="
                << flipped << " remove-values=[";
            for (const std::string& bid : input_bucket_ids)
                log << " " << BucketIdToNumber(bid);
            log << " ] inputs=" << input_bucket_ids.size()
                      << " insert=0.00s total=0.00s (inline)" << std::endl;
        });
    }
    retiring_level_guard.Retired();
    // Commit allocator visibility before physical retirement. Previously the
    // runs stayed `complete` until after unlink, so another scheduler could
    // legally rediscover a marker whose vpmeta/SSTs had already disappeared.
    // Withdraw the entire input set atomically, but retain IDs and seq ranges
    // until RemoveRun below: readers holding the published transition can still
    // resolve age, and no pathname can be reused across the unlink boundary.
    {
        std::vector<uint32_t> retiring_ids;
        retiring_ids.reserve(input_bucket_ids.size());
        for (const std::string& bid : input_bucket_ids)
            retiring_ids.push_back(bucket_id_allocator->ParseBucketId(bid));
        std::error_code retire_ec;
        const bool injected = InjectIoFailure("compaction-source-retirement");
        if (injected) retire_ec = std::error_code(errno ? errno : EIO, std::system_category());
        if (injected || !bucket_id_allocator->MarkRunsRetiring(retiring_ids, retire_ec)) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: allocator retirement boundary failed: "
                          << retire_ec.message() << std::endl;
            });
            if (!injected && retire_ec == std::errc::state_not_recoverable)
                FailInvariant("compaction-source-retirement-state");
            FailIoTerminal(retire_ec ? retire_ec.value() : EIO, "compaction-source-retirement");
        }
    }
    // Routes now name the published output.  Readers that resolved an input
    // before that publication may still be between metadata resolution and
    // their page read; let the owner drain those leases before unlinking.
    if (on_inputs_quiesce) on_inputs_quiesce(input_bucket_ids);
    const auto t_input_quiesce_done = std::chrono::steady_clock::now();
    for (size_t j = 0; j < input_bucket_ids.size(); ++j) {
        const std::string& bucket_id = input_bucket_ids[j];
        // Remove both recovery commit points first. If power fails after this
        // directory sync, allocator recovery treats the marker as orphaned and
        // never publishes a source whose SST deletion is only partly durable.
        RemoveCompactionArtifact(data_directory + "/" + bucket_id + ".vpmeta", "compaction-source-commit-point");
        RemoveCompactionArtifact(data_directory + "/" + bucket_id + ".rmeta", "compaction-source-commit-point");
        RemoveCompactionArtifact(data_directory + "/" + bucket_id + ".rmanifest", "compaction-source-commit-point");
        {
            int dir_fd = detail::OpenFlushFile(data_directory,
                O_RDONLY | O_DIRECTORY | O_CLOEXEC, "source-directory-open");
            detail::StorageFdGuard directory_owner(dir_fd);
            detail::SyncUnreplayableFile(dir_fd, "source-directory-fsync");
            detail::CloseUnreplayableFile(dir_fd, "source-directory-close");
        }
        if (std::error_code fragment_ec =
                BucketMetadata::remove_runmeta_fragments(
                    data_directory, bucket_id);
            fragment_ec) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                log << "[tiering] FATAL: source fragment cleanup failed: "
                          << fragment_ec.message() << std::endl;
            });
            FailIoTerminal(fragment_ec.value(), "compaction-source-fragments");
        }
        for (size_t s = 0; s < input_runs[j].sst_paths.size(); ++s)
            RetireSstAndTrl(input_runs[j].sst_paths[s], input_metadata[j]->physical_files);
        if (input_metadata[j]->range_tombstones) {
            if (auto range_ec = BucketMetadata::remove_range_sidecars(data_directory, bucket_id)) {
                axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "compaction", [&](std::ostream& log) {
                    log << "[tiering] FATAL: source range-sidecar cleanup failed: "
                              << range_ec.message() << std::endl;
                });
                FailIoTerminal(range_ec.value(), "compaction-source-ranges");
            }
        }
        RemoveCompactionArtifact(data_directory + "/" + bucket_id + ".bmeta", "compaction-source-artifact");
        RemoveCompactionArtifact(data_directory + "/" + bucket_id + ".csmeta", "compaction-source-artifact");
    }

    {
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
            log << "[tiering] free-inputs";
            for (const std::string& bid : input_bucket_ids) log << " " << bid;
            log << " (out=" << output_bucket_id << ")" << std::endl;
        });
    }
    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        std::error_code rec_ec;
        if (!bucket_id_allocator->RemoveRun(id, rec_ec)) {
            FailIoTerminal(rec_ec ? rec_ec.value() : EIO, "compaction-source-registry");
        }
    }

    {
        const auto t_f5 = std::chrono::steady_clock::now();
        commit_trace.Mark("merge-retire-delete");
        auto sec = [](std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double>(b - a).count();
        };
        LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
              // own format flags; see route-transfer-memory
            log << "[tiering] merge " << output_bucket_id << " phases:"
                      << std::fixed << std::setprecision(2)
                      << " prep=" << sec(t_f0, t_f1)
                      << " body=" << sec(t_f1, t_f2)
                      << " endw=" << sec(t_f2, t_f3)
                      << " reg=" << sec(t_f3, t_f4)
                      << " transfer=" << sec(t_f4, t_route_transfer_done)
                      << " quiesce=" << sec(t_route_transfer_done, t_input_quiesce_done)
                      << " delete=" << sec(t_input_quiesce_done, t_f5)
                      << " sweep+del=" << sec(t_f4, t_f5)
                      << " total=" << sec(t_f0, t_f5)
                      << " P=" << P_eff << '\n';
        });
        if (fragment_image_writes != 0) {
            const uint64_t actual_bytes =
                fragment_image_bytes + fragment_manifest_bytes;
            const uint64_t avoided_bytes = former_flat_image_bytes > actual_bytes
                ? former_flat_image_bytes - actual_bytes : 0;
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Info, "compaction", [&](std::ostream& log) {
                log << "[tiering] fragment-metadata " << output_bucket_id
                          << " image-writes=" << fragment_image_writes
                          << " image-bytes=" << fragment_image_bytes
                          << " manifest-writes=" << fragment_manifest_writes
                          << " manifest-bytes=" << fragment_manifest_bytes
                          << " actual-bytes=" << actual_bytes
                          << " former-flat-bytes=" << former_flat_image_bytes
                          << " avoided-bytes=" << avoided_bytes << std::endl;
            });
        }
    }
    return metadata;
}

// First key of an sstable file — the partition-splitter and subset-selection
// source for partitioned merges (docs/partitioned_merges.md). The KV stream
// is continuous across a run's sstables (a record may straddle a rotation),
// so byte 2 of page 0 is NOT always a record start. Page 0's 2-byte header
// holds the in-page offset of the first record START (0 = the whole page is
// the tail of a straddler) — parse the first FRESH record from there.
// Reads two pages so a key spanning page 0's payload still parses. Returns
// empty on any error — callers fall back to fewer/no splitters or an
// unpartitioned merge, never to a wrong boundary.
std::vector<uint8_t> SstableFirstKey(const std::string& sst_path, uint32_t record_format, uint32_t page_format) {
    std::vector<uint8_t> key;
    const int fd = axiom::storage::open(sst_path.c_str(), O_RDONLY);
    if (fd < 0) return key;
    uint8_t raw[2 * kPageSize];
    const ssize_t n = axiom::storage::read(fd, raw, sizeof(raw));
    axiom::storage::close(fd);
    if (n < static_cast<ssize_t>(kPageSize)) return key;
    const size_t page_end = RecordPageEnd(page_format);
    if (!VerifyRecordPage(raw, page_format)) return key;
    const size_t h = RecordPageOffset(raw, record_format);
    if (h < 2 || h >= page_end) return key;  // continuation-only or corrupt page
    // Logical stream from the first fresh record (page 1's header stripped).
    std::vector<uint8_t> logical;
    logical.reserve(2 * (page_end - 2));
    logical.insert(logical.end(), raw + h, raw + page_end);
    if (n >= static_cast<ssize_t>(2 * kPageSize)) {
        if (!VerifyRecordPage(raw + kPageSize, page_format)) return key;
        logical.insert(logical.end(), raw + kPageSize + 2, raw + kPageSize + page_end);
    }
    const auto decoded = DecodeVarint64(logical.data(), logical.size());
    if (decoded.first == 0) return key;
    const uint64_t klen = decoded.first - (record_format == kTypedRecordFormat ? 1u : 0u);
    const size_t vbytes = decoded.second;
    if (vbytes == 0 || klen == 0 || vbytes + klen > logical.size()) return key;
    key.assign(logical.begin() + static_cast<long>(vbytes),
               logical.begin() + static_cast<long>(vbytes + klen));
    return key;
}

}  // namespace axiom
