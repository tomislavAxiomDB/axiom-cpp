#include "sep_compress.h"   // separator-stream codec knob (read-path Huffman table cost)
#include "storage_io.h"
#include "storage_fd_guard.h"
#include "fence_restart.h"
#include "flush.h"
#include "record_page.h"
#include "flush_sort_executor.h"
#include "parallel_flush.h"
#include "run_metadata_io.h"
#include "varint.h"
#include "trl_map.h"
#include "trl_segment_io.h"
#include "async_page_writer.h"
#include "byte_key_order.h"
#include "phase_trace.h"
#include <fstream>
#include <algorithm>
#include <utility>
#include <array>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <system_error>
#include <cerrno>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <zstd.h>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <ctime>

// Custom error category for flush operations
class FlushErrorCategory : public std::error_category {
public:
    const char* name() const noexcept override {
        return "flush";
    }
    
    std::string message(int ev) const override {
        switch (ev) {
            case 1: return "pages_before_flush cannot be zero";
            case 2: return "pages_before_flush exceeds SSTable size limit (16384 pages)";
            case 3: return "pages_before_flush must be a power of 2";
            case 4: return "pages_before_flush must be divisible by 8 for bitmap alignment";
            case 5: return "pages_before_flush must divide evenly into 16384 for SSTable boundary alignment";
            default: return "unknown flush error";
        }
    }
};

const FlushErrorCategory& flush_error_category() {
    static FlushErrorCategory category;
    return category;
}


namespace axiom {

namespace {

struct FlushProfileAtomic {
    std::atomic<uint64_t> flushes{0};
    std::atomic<uint64_t> successful_flushes{0};
    std::atomic<uint64_t> records_snapshotted{0};
    std::atomic<uint64_t> records_emitted{0};
    std::atomic<uint64_t> sstables_emitted{0};
    std::atomic<uint64_t> chunks_emitted{0};
    std::atomic<uint64_t> total_ns{0};
    std::atomic<uint64_t> snapshot_sort_ns{0};
    std::atomic<uint64_t> page_acquire_ns{0};
    std::atomic<uint64_t> page_drain_ns{0};
    std::atomic<uint64_t> route_batch_ns{0};
    std::atomic<uint64_t> route_witness_ns{0};
    std::atomic<uint64_t> fence_encode_ns{0};
    std::atomic<uint64_t> sstable_fsync_ns{0};
    std::atomic<uint64_t> metadata_fsync_ns{0};
    std::atomic<uint64_t> trl_segment_ns{0};
};

FlushProfileAtomic& FlushProfileCounters() {
    static FlushProfileAtomic counters;
    return counters;
}

uint64_t ElapsedNs(std::chrono::steady_clock::time_point begin) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - begin).count());
}

// L0 reserves its recency marker before writing the run. Recovery therefore
// treats the presence of .vpmeta as the split-format commit, not merely as
// another file. Publish it only after SSTs, witnesses and BOTH fence images
// are durable. A partial bitmap must never appear under the committed name.
std::error_code PublishFlushBitmap(const std::string& directory,
                                  const std::string& path,
                                  const BucketMetadataBytes& bitmap) {
    const std::string temporary = path + ".tmp";
    int fd = axiom::storage::open(temporary.c_str(),
        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int directory_fd = -1;
    const auto fail = [&](int error) {
        if (fd >= 0) axiom::storage::close(fd);
        if (directory_fd >= 0) axiom::storage::close(directory_fd);
        std::error_code ignored;
        axiom::storage::fs::remove(temporary, ignored);
        return std::error_code(error ? error : EIO, std::system_category());
    };
    if (fd < 0) return fail(errno);
    size_t written = 0;
    while (written < bitmap.size()) {
        const ssize_t n = axiom::storage::write(
            fd, bitmap.data() + written, bitmap.size() - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail(n < 0 ? errno : EIO);
        written += static_cast<size_t>(n);
    }
    const auto sync = [](int descriptor) {
        int result;
        do { result = axiom::storage::fsync(descriptor); }
        while (result != 0 && errno == EINTR);
        return result;
    };
    if (sync(fd) != 0) return fail(errno);
    const int closed = axiom::storage::close(fd);
    fd = -1;
    if (closed != 0) return fail(errno);
    directory_fd = axiom::storage::open(directory.c_str(),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory_fd < 0 || sync(directory_fd) != 0) return fail(errno);
    // The first directory barrier persists every prerequisite name. The
    // second persists the commit itself before the caller retires its WAL.
    if (axiom::storage::rename(temporary.c_str(), path.c_str()) != 0 ||
        sync(directory_fd) != 0) return fail(errno);
    const int directory_closed = axiom::storage::close(directory_fd);
    directory_fd = -1;
    if (directory_closed != 0) return fail(errno);
    return {};
}

struct FlushProfileScope {
    std::chrono::steady_clock::time_point started =
        std::chrono::steady_clock::now();
    bool success = false;
    uint64_t records_snapshotted = 0;
    uint64_t records_emitted = 0;
    uint64_t sstables_emitted = 0;
    uint64_t chunks_emitted = 0;
    uint64_t snapshot_sort_ns = 0;
    uint64_t page_acquire_ns = 0;
    uint64_t page_drain_ns = 0;
    uint64_t route_batch_ns = 0;
    uint64_t route_witness_ns = 0;
    uint64_t fence_encode_ns = 0;
    uint64_t sstable_fsync_ns = 0;
    uint64_t metadata_fsync_ns = 0;
    uint64_t trl_segment_ns = 0;

    ~FlushProfileScope() {
        FlushProfileAtomic& c = FlushProfileCounters();
        c.flushes.fetch_add(1, std::memory_order_relaxed);
        if (success)
            c.successful_flushes.fetch_add(1, std::memory_order_relaxed);
        c.records_snapshotted.fetch_add(records_snapshotted,
                                        std::memory_order_relaxed);
        c.records_emitted.fetch_add(records_emitted,
                                    std::memory_order_relaxed);
        c.sstables_emitted.fetch_add(sstables_emitted,
                                    std::memory_order_relaxed);
        c.chunks_emitted.fetch_add(chunks_emitted,
                                  std::memory_order_relaxed);
        c.total_ns.fetch_add(ElapsedNs(started), std::memory_order_relaxed);
        c.snapshot_sort_ns.fetch_add(snapshot_sort_ns,
                                     std::memory_order_relaxed);
        c.page_acquire_ns.fetch_add(page_acquire_ns,
                                    std::memory_order_relaxed);
        c.page_drain_ns.fetch_add(page_drain_ns, std::memory_order_relaxed);
        c.route_batch_ns.fetch_add(route_batch_ns, std::memory_order_relaxed);
        c.route_witness_ns.fetch_add(route_witness_ns,
                                     std::memory_order_relaxed);
        c.fence_encode_ns.fetch_add(fence_encode_ns,
                                    std::memory_order_relaxed);
        c.sstable_fsync_ns.fetch_add(sstable_fsync_ns,
                                     std::memory_order_relaxed);
        c.metadata_fsync_ns.fetch_add(metadata_fsync_ns,
                                      std::memory_order_relaxed);
        c.trl_segment_ns.fetch_add(trl_segment_ns,
                                   std::memory_order_relaxed);
    }
};

}  // namespace

FlushProfileStats GetFlushProfileStats() {
    const FlushProfileAtomic& c = FlushProfileCounters();
    return {
        c.flushes.load(std::memory_order_relaxed),
        c.successful_flushes.load(std::memory_order_relaxed),
        c.records_snapshotted.load(std::memory_order_relaxed),
        c.records_emitted.load(std::memory_order_relaxed),
        c.sstables_emitted.load(std::memory_order_relaxed),
        c.chunks_emitted.load(std::memory_order_relaxed),
        c.total_ns.load(std::memory_order_relaxed),
        c.snapshot_sort_ns.load(std::memory_order_relaxed),
        c.page_acquire_ns.load(std::memory_order_relaxed),
        c.page_drain_ns.load(std::memory_order_relaxed),
        c.route_batch_ns.load(std::memory_order_relaxed),
        c.route_witness_ns.load(std::memory_order_relaxed),
        c.fence_encode_ns.load(std::memory_order_relaxed),
        c.sstable_fsync_ns.load(std::memory_order_relaxed),
        c.metadata_fsync_ns.load(std::memory_order_relaxed),
        c.trl_segment_ns.load(std::memory_order_relaxed),
    };
}

std::optional<BucketMetadata> FlushMemtables(const std::vector<Memtable*>& memtables,
    const std::string& bucket_id,
    const std::string& data_directory,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    TRLMap* trl_map,
    std::error_code& error,
    FlushSortExecutor* sort_executor,
    bool align_small_records,
    size_t reserved_workspace_bytes, uint32_t record_format, uint64_t file_number,
    const VersionRetention* retention) {

    FlushProfileScope profile;

    error.clear(); // Initialize to success
    if (file_number == UINT64_MAX || (retention && record_format != kTypedRecordFormat)) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    const std::string physical_stem = PhysicalRunStem(bucket_id, file_number);
    const VersionRetention merge_retention;
    const bool merges = std::any_of(memtables.begin(), memtables.end(),
        [](const Memtable* table) { return table->HasMergeOperands(); });
    if (retention && !retention->NeedsHistory() && !merges) retention = nullptr;
    if (!retention && merges) retention = &merge_retention;
    if (merges && record_format != kTypedRecordFormat) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }

    uint64_t record_base_seq = UINT64_MAX, record_max_seq = 0;
    for (const Memtable* table : memtables) {
        if (const auto range = table->GetSequenceRange()) {
            record_base_seq = std::min(record_base_seq, range->first);
            record_max_seq = std::max(record_max_seq, range->second);
        }
    }
    if (record_base_seq == UINT64_MAX) record_base_seq = 0;
    uint32_t has_point_deletions = 0;
    uint32_t has_multi_versions = 0;
    uint32_t has_merge_operands = 0;
    uint64_t point_max_seq = 0;
    RangeTombstoneImage::Ptr range_tombstones;
    std::vector<RangeTombstoneSource> range_sources;
    size_t range_workspace_bytes = 0;
    for (const Memtable* table : memtables) {
        if (table->RangeTombstones().empty()) continue;
        if (record_format != kTypedRecordFormat ||
            table->RangeWorkspaceBytes() > SIZE_MAX - range_workspace_bytes) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        range_sources.push_back({&table->RangeTombstones(), table->SequenceBase()});
        range_workspace_bytes += table->RangeWorkspaceBytes();
    }
    if (!range_sources.empty()) {
        const auto status = MergeRangeTombstoneImages(
            range_sources, range_workspace_bytes, 0, &range_tombstones);
        if (!status.ok()) {
            error = status.IsBusy() ? std::make_error_code(std::errc::not_enough_memory)
                                    : std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
    }

    if (memtables.empty()) {
        error = std::make_error_code(std::errc::invalid_argument); // No memtables to flush
        return std::nullopt;
    }

    // Validate that pages_before_flush is a power of 2 and divisible by 8
    // This ensures it divides evenly into 16384 (SSTable size limit)
    // Divisible by 8 ensures bitmap packing aligns (8 pages/byte for valid pages, 4 pages/byte for prefix lengths)
    // Must divide evenly into 16384 so SSTable boundary aligns with buffer flush boundary
    if (pages_before_flush == 0) {
        error = std::error_code(1, flush_error_category());
        return std::nullopt;
    }
    if (pages_before_flush > 16384) {
        error = std::error_code(2, flush_error_category());
        return std::nullopt;
    }
    if ((pages_before_flush & (pages_before_flush - 1)) != 0) {
        error = std::error_code(3, flush_error_category());
        return std::nullopt;
    }
    if ((pages_before_flush % 8) != 0) {
        error = std::error_code(4, flush_error_category());
        return std::nullopt;
    }
    if ((16384 % pages_before_flush) != 0) {
        error = std::error_code(5, flush_error_category());
        return std::nullopt;
    }
    
    // Compute filenames based on bucket_id, prepending data_directory
    const std::string bmeta_file_path = data_directory + "/" + bucket_id + ".bmeta";
    const std::string vpmeta_file_path = data_directory + "/" + bucket_id + ".vpmeta";
    const std::string csmeta_file_path = data_directory + "/" + bucket_id + ".csmeta";

    // Key-sorted snapshots of each memtable (spans into the memtable arenas;
    // the sets are locked/rotated, so the arenas outlive this flush). The
    // snapshots must stay alive for the whole merge.
    using RecordIterator = MemtableSnapshot::const_iterator;
    std::vector<MemtableSnapshot> snapshots;
    std::vector<size_t> max_key_lengths;
    PhaseTrace flush_trace(bucket_id);
    const auto snapshot_t0 = std::chrono::steady_clock::now();
    try {
        if (sort_executor != nullptr) {
            snapshots = sort_executor->BuildSortedSnapshots(memtables,
                trl_map != nullptr && sort_executor->thread_count() >= 2
                    ? &max_key_lengths : nullptr, retention);
        } else {
            snapshots.reserve(memtables.size());
            for (const Memtable* memtable : memtables) {
                snapshots.push_back(retention ? memtable->SnapshotSortedWithHistory(*retention)
                                              : memtable->SnapshotSorted());
            }
        }
    } catch (const std::bad_alloc&) {
        profile.snapshot_sort_ns += ElapsedNs(snapshot_t0);
        error = std::error_code(ENOMEM, std::system_category());
        return std::nullopt;
    }
    profile.snapshot_sort_ns += ElapsedNs(snapshot_t0);
    flush_trace.Mark("flush.sort");
    size_t snapshot_record_count = 0;
    for (const MemtableSnapshot& snapshot : snapshots)
        snapshot_record_count += snapshot.size();
    profile.records_snapshotted = snapshot_record_count;

    if (snapshot_record_count == 0 && range_tombstones) {
        BucketMetadata metadata;
        metadata.bucket_id = bucket_id;
        metadata.file_number = file_number;
        try {
            size_t consumed = 0;
            if (bucket_id.compare(0, 7, "bucket-") != 0) throw std::invalid_argument("bucket id");
            metadata.bucket_number = std::stoull(bucket_id.substr(7), &consumed);
            if (consumed != bucket_id.size() - 7 || metadata.bucket_number > UINT16_MAX)
                throw std::invalid_argument("bucket id");
        } catch (const std::exception&) {
            error = std::make_error_code(std::errc::invalid_argument);
            return std::nullopt;
        }
        metadata.record_format = record_format;
        metadata.page_format = kChecksummedPageFormat;
        metadata.checksum_kind = kXxh3PageChecksum;
        metadata.record_base_seq = record_base_seq;
        metadata.record_max_seq = record_max_seq;
        metadata.point_max_seq = 0; // Range-only run.
        metadata.range_tombstones = std::move(range_tombstones);
        error = metadata.finalize_runmeta_atomic(data_directory);
        if (error) return std::nullopt;
        profile.success = true;
        return metadata;
    }

    if (sort_executor != nullptr) {
        uint64_t input_bytes = 0;
        if (retention) {
            // GetSize describes current heads. Retained history can be larger;
            // bound physical lane IDs from the selected records themselves.
            // This adds one pointer pass only to a history-bearing flush.
            for (const auto& snapshot : snapshots)
                for (const auto& record : snapshot)
                    input_bytes += static_cast<uint64_t>(record.key().len) + record.value().len + 20;
        } else for (const Memtable* memtable : memtables) input_bytes += memtable->GetSize();
        // Physical SST reservations must also cover the typed record headers.
        if (!retention && record_format == kTypedRecordFormat)
            input_bytes += static_cast<uint64_t>(snapshot_record_count) * 11;
        FlushProfileStats parallel;
        bool selected = false;
        size_t max_key_length = 0;
        for (size_t length : max_key_lengths)
            max_key_length = std::max(max_key_length, length);
        auto output = FlushSortedRanges(snapshots, snapshot_record_count,
            input_bytes, max_key_length, bucket_id, data_directory, pages_before_flush,
            chunk_num_pages, zstd_compression_level, trl_map, *sort_executor,
            align_small_records, flush_trace, parallel, selected, error,
            reserved_workspace_bytes, record_format, record_base_seq, record_max_seq,
            range_tombstones, file_number, retention);
        if (selected) {
            profile.success = parallel.successful_flushes != 0;
            profile.records_emitted = parallel.records_emitted;
            profile.sstables_emitted = parallel.sstables_emitted;
            profile.chunks_emitted = parallel.chunks_emitted;
            profile.page_acquire_ns = parallel.page_acquire_ns;
            profile.page_drain_ns = parallel.page_drain_ns;
            profile.route_batch_ns = parallel.route_batch_ns;
            profile.route_witness_ns = parallel.route_witness_ns;
            profile.fence_encode_ns = parallel.fence_encode_ns;
            profile.sstable_fsync_ns = parallel.sstable_fsync_ns;
            profile.metadata_fsync_ns = parallel.metadata_fsync_ns;
            profile.trl_segment_ns = parallel.trl_segment_ns;
            return output;
        }
    }

    struct FlushCursor {
        RecordIterator current;
        RecordIterator end;
        uint64_t key_prefix = 0;
        uint64_t sequence_base = 0;
        void RefreshPrefix() {
            if (current == end) { key_prefix = 0; return; }
            const MemSpan key = current->key();
            key_prefix = detail::KeyPrefix8(key.data, key.len);
        }
    };
    // Bundle the existing two iterators and one fixed prefix per shard. No
    // per-record cached-key array or additional snapshot is introduced.
    std::vector<FlushCursor> cursors;
    cursors.reserve(snapshots.size());
    for (const auto& snap : snapshots) {
        cursors.push_back({snap.begin(), snap.end(), 0, snap.sequence_base});
        cursors.back().RefreshPrefix();
    }

    // Winner tree over the current head of every sorted snapshot. The old
    // merge scanned every shard three times per emitted key (minimum, newest
    // duplicate, advance), making the write-concurrency knob an O(shards)
    // flush tax. A leaf changes only when its iterator advances, so repairing
    // its root path costs O(log shards) comparisons and no allocations in the
    // record loop. Equal keys choose the lower shard first; the loop below
    // consumes the entire equal-key group and independently selects its newest
    // sequence number, preserving the previous deterministic tie behavior.
    const size_t no_iterator = cursors.size();
    size_t merge_leaf_base = 1;
    while (merge_leaf_base < cursors.size()) merge_leaf_base <<= 1;
    std::vector<size_t> merge_tree(merge_leaf_base * 2, no_iterator);
    const auto compare_key = [](const FlushCursor& cursor, uint64_t prefix, const MemSpan& key) {
        if (cursor.key_prefix != prefix) return cursor.key_prefix < prefix ? -1 : 1;
        const MemSpan current = cursor.current->key();
        return detail::CompareKeyBytesAfterPrefix(cursor.key_prefix, current.data, current.len,
                                                  prefix, key.data, key.len);
    };
    const auto choose_winner = [&](size_t a, size_t b) {
        if (a == no_iterator) return b;
        if (b == no_iterator) return a;
        // Do not touch record headers/bytes when cached ordering is decisive.
        if (cursors[a].key_prefix != cursors[b].key_prefix)
            return cursors[a].key_prefix < cursors[b].key_prefix ? a : b;
        const int order = compare_key(cursors[a], cursors[b].key_prefix, cursors[b].current->key());
        if (order < 0) return a;
        if (order > 0) return b;
        if (retention) {
            const uint64_t a_seq = cursors[a].sequence_base + cursors[a].current->sequence_number();
            const uint64_t b_seq = cursors[b].sequence_base + cursors[b].current->sequence_number();
            if (a_seq != b_seq) return a_seq > b_seq ? a : b;
        }
        return std::min(a, b);
    };
    for (size_t i = 0; i < cursors.size(); ++i) {
        if (cursors[i].current != cursors[i].end) merge_tree[merge_leaf_base + i] = i;
    }
    for (size_t node = merge_leaf_base; node-- > 1;) {
        merge_tree[node] = choose_winner(merge_tree[node * 2],
                                         merge_tree[node * 2 + 1]);
    }
    const auto advance_merge_iterator = [&](size_t i) {
        ++cursors[i].current;
        cursors[i].RefreshPrefix();
        size_t node = merge_leaf_base + i;
        merge_tree[node] = cursors[i].current == cursors[i].end ? no_iterator : i;
        while ((node >>= 1) != 0) {
            merge_tree[node] = choose_winner(merge_tree[node * 2],
                                             merge_tree[node * 2 + 1]);
        }
    };

    uint64_t sstable_id = 0;
    auto segment_id_for = [&](uint64_t id) {
        std::ostringstream name;
        name << physical_stem << "-" << std::hex << std::setfill('0')
             << std::setw(4) << id;
        return name.str();
    };
    std::string current_sstable_segment_id = segment_id_for(sstable_id);
    std::ostringstream sstable_name;
    sstable_name << data_directory << "/" << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    std::string sstable_file_path = sstable_name.str();

    int sstable_fd = axiom::storage::open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
    detail::StorageFdGuard sstable_fd_owner(sstable_fd);
    if (sstable_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open SSTable file
        return std::nullopt;
    }

    // Open bmeta file for fence entries (append mode)
    int bmeta_fd = axiom::storage::open(bmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    detail::StorageFdGuard bmeta_fd_owner(bmeta_fd);
    if (bmeta_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open bmeta file
        axiom::storage::close(std::exchange(sstable_fd, -1));
        return std::nullopt;
    }

    // Open csmeta file for inter-chunk separators (append mode)
    int csmeta_fd = axiom::storage::open(csmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    detail::StorageFdGuard csmeta_fd_owner(csmeta_fd);
    if (csmeta_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open csmeta file
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        return std::nullopt;
    }

    // Page writes go through AsyncPageWriter so this thread never blocks on the
    // device: it fills one 4096-aligned buffer while the writer thread drains
    // the previously filled ones. See the class comment for the measurement
    // that motivated it (we were at ~41% of this device's capability with CPU
    // at only ~68% — latency-bound, not bandwidth-bound).
    const size_t buffer_size = 4096 * pages_before_flush;
    AsyncPageWriter page_writer(buffer_size, kAsyncWriteBuffers);
    if (page_writer.alloc_failed()) {
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        error = std::error_code(ENOMEM, std::system_category()); // Memory allocation failed
        return std::nullopt;
    }
    const auto initial_acquire_t0 = std::chrono::steady_clock::now();
    uint8_t* output_buffer = page_writer.Acquire();  // zeroed by the pool
    profile.page_acquire_ns += ElapsedNs(initial_acquire_t0);

    std::vector<uint8_t> ovp_acc(pages_before_flush);
    BucketMetadataBytes output_valid_pages;

    std::vector<uint8_t> separator_acc(0); // Temporary separator accumulator for within chunks
    uint64_t num_seps = 0;
    BucketMetadataVector<ChunkEntry> chunk_objects; // Chunk entries with compressed data
    BucketMetadataVector<BucketMetadataBytes> chunk_seps; // Separators between chunks
    uint64_t chunk_start_page = 0;
    uint64_t chunk_valid_pages = 0;  // valid pages in the CURRENT (open) chunk
    // uint64_t chunk_end_page = 0;
    uint64_t chunk_data_size = 0;
    uint64_t chunks_written = 0; // Track how many chunks have been written to disk

    BucketMetadataVector<uint64_t> sstable_ids_created;  // Track all SSTable IDs created
    sstable_ids_created.push_back(0);  // Track initial SSTable ID
    // uint64_t last_byte_pos = 0;
    uint64_t last_byte_pos = 2;
    uint64_t pages_written = 0;
    uint64_t total_pages_written = 0;
    MemSpan last_key;
    bool have_last_key = false;

    size_t log_first_k = 0;
    const char* env = std::getenv("AXIOM_FLUSH_LOG_FIRST_K");
    if (env && *env) {
        try { log_first_k = static_cast<size_t>(std::stoull(env)); } catch (...) {}
    }
    size_t num_kvs_written = 0;
    const bool verify_flush_hashes =
        std::getenv("AXIOM_VERIFY_FLUSH_HASHES") != nullptr;
    const bool verify_flush_routes =
        std::getenv("AXIOM_VERIFY_FLUSH_ROUTES") != nullptr;

    // Close the current chunk at end_page (exclusive, global page index).
    // The ONLY way a ChunkEntry is created: called at the 1024th-valid-page
    // boundary and at end-of-run, unconditionally. Zero accumulated separators
    // is a legitimate single-valid-page chunk (empty stream, valid zstd frame).
    // Invariants hold by construction: every chunk emitted exactly once with
    // its final range; inter-chunk separators = chunks - 1.
    auto close_current_chunk = [&](uint64_t end_page) -> bool {
        std::vector<uint8_t> encoded;
        const auto fence_t0 = std::chrono::steady_clock::now();
        const bool built = BuildFenceBlob(
            separator_acc.data(), separator_acc.size(),
            static_cast<uint32_t>(num_seps), zstd_compression_level,
            RestartFenceEnabled(), &encoded);
        profile.fence_encode_ns += ElapsedNs(fence_t0);
        if (!built)
            return false;
        ChunkEntry entry;
        entry.start_page_index = chunk_start_page;
        entry.end_page_index = end_page;
        entry.num_separators = static_cast<uint32_t>(num_seps);
        entry.compressed_data = std::move(encoded);
        chunk_objects.push_back(std::move(entry));
        ++profile.chunks_emitted;
        const size_t compressed_bytes =
            chunk_objects.back().compressed_data.size();
        chunk_data_size += compressed_bytes + VarintSize(compressed_bytes);
        chunk_start_page = end_page;
        separator_acc.clear();
        num_seps = 0;
        return true;
    };

    // Extract bucket number from bucket_id (e.g., "bucket-5" -> 5)
    uint16_t bucket_id_uint16 = 0;
    size_t dash_pos = bucket_id.find('-');
    if (dash_pos != std::string::npos) {
        try {
            bucket_id_uint16 = static_cast<uint16_t>(std::stoull(bucket_id.substr(dash_pos + 1)));
        } catch (...) {
            error = std::make_error_code(std::errc::invalid_argument);
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            axiom::storage::close(std::exchange(csmeta_fd, -1));
            return std::nullopt;
        }
    } else {
        error = std::make_error_code(std::errc::invalid_argument);
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }

    // ONE live-index insert per FLUSH, not per sstable. A dense chunk rebuild costs
    // O(occupied slots) in every chunk the batch touches, and a batch spanning
    // the level touches all of them -- so the cost is per CALL, independent of
    // how many hashes it carries. Every sstable of this flush inserts the same
    // value (this bucket), so calling once per sstable paid that fixed cost N
    // times. Measured at steady state: 15.85% of all CPU came from the flush
    // side of PutHashBatchSection while the device sat at 46-52% with 7.4 of 8
    // cores busy. The per-SST recovery witness remains separate: it is emitted
    // from the same streamed hashes and fsync'd before publication, but is
    // replayed only when reopening the database, never during compaction.
    MmapLargeVector<uint64_t> flush_all_hashes(
        MmapLargeAllocator<uint64_t>("axiom-flush-work"));
    MmapLargeVector<uint64_t> segment_hashes(
        MmapLargeAllocator<uint64_t>("axiom-flush-work"));
    if (trl_map != nullptr) {
        size_t key_capacity = 0;
        for (const Memtable* table : memtables) key_capacity += table->GetEntryCount();
        flush_all_hashes.reserve(key_capacity);
        segment_hashes.reserve(65536);
    }
    auto flush_segment_hashes = [&]() {
        if (trl_map != nullptr && !segment_hashes.empty()) {
            const auto witness_t0 = std::chrono::steady_clock::now();
            trl_map->AppendHashesToSegment(segment_hashes.data(),
                                           segment_hashes.size(),
                                           current_sstable_segment_id);
            profile.route_witness_ns += ElapsedNs(witness_t0);
            segment_hashes.clear();
        }
    };

    flush_trace.Mark("flush.prepare");
    // One opt-in summary per production job, not per record or write buffer.
    // CPU belongs only to this producer thread; the existing wall timers may
    // contain CPU too and are not additive CPU categories. Capture acquisition
    // at this exact boundary so the initial prepare-side Acquire is excluded.
    const bool trace_production = PhaseTrace::Enabled();
    const auto thread_cpu_ns = [](uint64_t* result) {
        struct timespec ts {};
        if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return false;
        *result = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull +
                  static_cast<uint64_t>(ts.tv_nsec);
        return true;
    };
    const uint64_t production_acquire_begin = profile.page_acquire_ns;
    const uint64_t production_drain_begin = profile.page_drain_ns;
    const uint64_t production_sst_sync_begin = profile.sstable_fsync_ns;
    const uint64_t production_meta_sync_begin = profile.metadata_fsync_ns;
    const uint64_t production_segment_begin = profile.trl_segment_ns;
    const uint64_t production_witness_begin = profile.route_witness_ns;
    uint64_t production_cpu_begin = 0;
    const bool production_cpu_started =
        trace_production && thread_cpu_ns(&production_cpu_begin);
    const auto production_begin = trace_production
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    const uint64_t production_begin_unix_us = trace_production
        ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::system_clock::now().time_since_epoch()).count())
        : 0;
    // K-way merge loop. Records are span views into the immutable, rotated
    // memtable arenas. Advancing an iterator cannot invalidate a record or its
    // bytes, so the winning record remains safe while its leaf is repaired.
    const VersionRetention latest_only;
    VersionRetention::Cursor versions(retention ? *retention : latest_only);
    MemSpan considered_key;
    uint64_t considered_sequence = 0;
    bool have_considered = false;
    while (merge_tree[1] != no_iterator) {
        const size_t first_idx = merge_tree[1];
        const MemSpan min_key = cursors[first_idx].current->key();
        const uint64_t min_prefix = cursors[first_idx].key_prefix;
        const MemtableRecord* winner_record = &*cursors[first_idx].current;
        uint64_t winner_seq = cursors[first_idx].sequence_base + winner_record->sequence_number();

        // A history flush merges descending sequences and applies one plan
        // across shards. Ordinary flushes still collapse the whole key group.
        if (retention) {
            advance_merge_iterator(first_idx);
            const bool same_key = have_considered && min_key == considered_key;
            if (same_key && winner_seq == considered_sequence) continue;
            if (same_key && winner_seq > considered_sequence) {
                error = std::make_error_code(std::errc::illegal_byte_sequence);
                (void)page_writer.Drain();
                axiom::storage::close(std::exchange(sstable_fd, -1));
                axiom::storage::close(std::exchange(bmeta_fd, -1));
                axiom::storage::close(std::exchange(csmeta_fd, -1));
                return std::nullopt;
            }
            if (!same_key) versions.ResetKey();
            considered_key = min_key;
            considered_sequence = winner_seq;
            have_considered = true;
            if (!versions.Keep(winner_seq, winner_record->type())) continue;
        } else do {
            const size_t current_idx = merge_tree[1];
            const MemtableRecord* current_record = &*cursors[current_idx].current;
            const uint64_t current_seq = cursors[current_idx].sequence_base +
                current_record->sequence_number();
            if (current_seq > winner_seq) {
                winner_record = current_record;
                winner_seq = current_seq;
            }
            advance_merge_iterator(current_idx);
        } while (merge_tree[1] != no_iterator &&
                 compare_key(cursors[merge_tree[1]], min_prefix, min_key) == 0);

        // The sealed arena owns these bytes until this flush returns. Keep
        // spans all the way into the page buffer: materializing key, value,
        // and then a combined KV record used to allocate and copy every item
        // twice before the actual page-buffer copy.
        const MemSpan key = winner_record->key();
        const MemSpan value = winner_record->value();
        const bool continues_group = have_last_key && key == last_key;
        has_multi_versions |= static_cast<uint32_t>(continues_group);
        has_merge_operands |= static_cast<uint32_t>(winner_record->type() == RecordType::kMerge);
        point_max_seq = std::max(point_max_seq, winner_seq);
        ++profile.records_emitted;
        has_point_deletions |= static_cast<uint32_t>(IsDeletion(winner_record->type()));
        
        // Compute once for the whole live-map batch. Per-SST attribution must
        // wait until begin_record: alignment padding can itself seal this SST.
        uint64_t route_hash = 0;
        if (trl_map != nullptr && !continues_group) {
            // The compact slot keeps only a 32-bit lookup tag. Recompute the
            // full route hash once for each emitted winner. MemSpanHash maps
            // an empty key to zero, while TRLMap::HashOfKey hashes the empty
            // byte string, so retain the old flush behavior for that edge.
            route_hash =
                key.len != 0 ? winner_record->hash()
                             : trl_map->HashOfKey(key.data, key.len);
            if (verify_flush_hashes &&
                route_hash != trl_map->HashOfKey(key.data, key.len)) {
                std::fprintf(stderr,
                             "[flush-verify] FATAL retained hash mismatch "
                             "bucket=%s seq=%llu retained=%llu recomputed=%llu\n",
                             bucket_id.c_str(),
                             static_cast<unsigned long long>(winner_seq),
                             static_cast<unsigned long long>(route_hash),
                             static_cast<unsigned long long>(
                                 trl_map->HashOfKey(key.data, key.len)));
                std::abort();
            }
            flush_all_hashes.push_back(route_hash);
        }

        EncodedRecordHeader header;
        if (!header.Encode(record_format, record_base_seq, key.len, value.len,
                           winner_seq, winner_record->type())) {
            error = std::make_error_code(std::errc::value_too_large);
            (void)page_writer.Drain();
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            axiom::storage::close(std::exchange(csmeta_fd, -1));
            return std::nullopt;
        }

        const auto& key_varint = header.key_length;
        const auto& value_varint = header.metadata;
        const size_t key_varint_size = header.key_length_bytes;
        const size_t value_varint_size = header.metadata_bytes;

        // Record-start metadata must be emitted AFTER optional tail padding:
        // the fence/header belongs to the next page, not the page we sealed.
        auto begin_record = [&]() -> bool {
        if (trl_map != nullptr && !continues_group) {
            segment_hashes.push_back(route_hash);
            if (segment_hashes.size() >= 65536) flush_segment_hashes();
        }
        if (ovp_acc[pages_written] == 0) {
            // if first key in page, write offset to page header
            size_t offset = last_byte_pos%4096;
            WriteRecordPageHeader(output_buffer + last_byte_pos - offset,
                                  static_cast<uint16_t>(offset), continues_group);
            
            if (have_last_key) {
                // Find depth at which keys differ
                size_t diff_depth = 0;
                const size_t min_len = std::min<size_t>(key.len, last_key.len);
                while (diff_depth < min_len &&
                       key.data[diff_depth] == last_key.data[diff_depth]) {
                    diff_depth++;
                }
                // Compute minimal separator: S such that last_key < S <= key
                // Separator is key[0..diff_depth] (inclusive), which is diff_depth + 1 bytes
                if (diff_depth >= key.len && !continues_group) {
                    error = std::make_error_code(std::errc::invalid_argument);
                    return false;
                }
                const size_t separator_size = continues_group ? key.len : diff_depth + 1;

                if (chunk_valid_pages == chunk_num_pages) {
                    // This page begins a NEW chunk; the boundary separator IS
                    // the inter-chunk separator, by definition.
                    if (!close_current_chunk(sstable_id * 16384 + total_pages_written + pages_written)) {
                        error = std::make_error_code(std::errc::invalid_argument);
                        return false;
                    }
                    chunk_seps.emplace_back();
                    if (separator_size != 0)
                        chunk_seps.back().assign(key.data, key.data + separator_size);
                    chunk_valid_pages = 0;
                } else {
                    // Insert separator into separator accumulator
                    const size_t separator_varint_size = VarintSize(separator_size);
                    const size_t old_size = separator_acc.size();
                    separator_acc.resize(
                        old_size + separator_varint_size + separator_size);
                    EncodeVarint(separator_acc.data() + old_size,
                                 separator_varint_size, separator_size);
                    if (separator_size != 0)
                        std::memcpy(separator_acc.data() + old_size + separator_varint_size,
                                    key.data, separator_size);
                    num_seps++;
                }
            }
            chunk_valid_pages++;
        }
        // set "valid page" flag to 1
        ovp_acc[pages_written] = 1;
        last_key = key;
        have_last_key = true;

        if (log_first_k > 0 && num_kvs_written < log_first_k) {
            const size_t stream_pos_base = total_pages_written * buffer_size + last_byte_pos;
            const size_t key_varint_start = stream_pos_base;
            const size_t key_start = stream_pos_base + key_varint_size;
            const size_t value_varint_start = stream_pos_base + key_varint_size + key.len;
            const size_t value_start = value_varint_start + value_varint_size;
            auto hex = [](const uint8_t* p, size_t n) {
                std::ostringstream o;
                o << std::hex << std::setfill('0');
                for (size_t i = 0; i < n; i++) o << std::setw(2) << static_cast<unsigned>(p[i]);
                return o.str();
            };
            std::cerr << "[flush] --- item index " << num_kvs_written << " ---" << std::endl;
            std::cerr << "[flush]   key_len_varint stream_pos=" << key_varint_start
                      << " in_page=" << (key_varint_start % 4096)
                      << " decoded=" << key.len << " varint_bytes=" << key_varint_size
                      << " varint_hex=" << hex(key_varint.data(), key_varint_size) << std::endl;
            std::cerr << "[flush]   key_start stream_pos=" << key_start
                      << " in_page=" << (key_start % 4096) << std::endl;
            std::cerr << "[flush]   value_len_varint stream_pos=" << value_varint_start
                      << " in_page=" << (value_varint_start % 4096)
                      << " decoded=" << value.len << " varint_bytes=" << value_varint_size
                      << " varint_hex=" << hex(value_varint.data(), value_varint_size) << std::endl;
            std::cerr << "[flush]   value_start stream_pos=" << value_start
                      << " in_page=" << (value_start % 4096) << std::endl;
            num_kvs_written++;
        }
        return true;
        };

        struct ByteSlice {
            const uint8_t* data;
            size_t size;
        };
        const size_t encoded_size =
            key_varint_size + key.len + value_varint_size + value.len;
        const size_t page_offset = last_byte_pos % 4096;
        const size_t remaining = kChecksummedPageEnd - page_offset;
        const size_t padding =
            align_small_records && encoded_size <= kChecksummedPagePayload && page_offset > 2 &&
                    remaining < encoded_size
                ? remaining
                : 0;
        static constexpr std::array<uint8_t, 4096> kZeroPadding{};
        const std::array<ByteSlice, 5> record{{
            {kZeroPadding.data(), padding},
            {key_varint.data(), key_varint_size},
            {key.data, key.len},
            {value_varint.data(), value_varint_size},
            {value.data, value.len},
        }};
        size_t slice_index = 0;
        size_t bytes_written = 0;
        bool record_begun = false;
        while (slice_index < record.size()) {
            if (slice_index == 1 && !record_begun) {
                if (!begin_record()) {
                    (void)page_writer.Drain();
                    axiom::storage::close(std::exchange(sstable_fd, -1));
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    axiom::storage::close(std::exchange(csmeta_fd, -1));
                    return std::nullopt;
                }
                record_begun = true;
            }
            const ByteSlice& slice = record[slice_index];
            if (bytes_written == slice.size) {
                ++slice_index;
                bytes_written = 0;
                continue;
            }
            // Calculate bytes to write to the current page
            size_t rem_in_page = kChecksummedPageEnd - (last_byte_pos % 4096);
            size_t to_copy = std::min(rem_in_page, slice.size - bytes_written);
            std::memcpy(output_buffer + last_byte_pos, slice.data + bytes_written, to_copy);
            
            // Update the bytes to write and the last byte position
            bytes_written += to_copy;
            last_byte_pos += to_copy;
            
            // Update the pages written and the last byte position
            if (last_byte_pos % kRecordPageBytes == kChecksummedPageEnd) {
                FinalizeRecordPage(output_buffer + last_byte_pos - kChecksummedPageEnd);
                last_byte_pos += kRecordPageBytes - kChecksummedPageEnd;
                ++pages_written;
            }

            if (pages_written == pages_before_flush) {
                // Hand the full buffer to the writer thread and take a fresh
                // one; this blocks only if every pooled buffer is still in
                // flight. Errors surface at the next Drain() (before any fsync,
                // rollover close, or metadata publish), so a failed page can
                // never be reported durable.
                page_writer.Submit(sstable_fd, output_buffer, buffer_size);
                const auto acquire_t0 = std::chrono::steady_clock::now();
                output_buffer = page_writer.Acquire();  // already zeroed
                profile.page_acquire_ns += ElapsedNs(acquire_t0);

                // Bitpack valid pages
                for (size_t i = 0; i < pages_before_flush; i += 8) {
                    uint8_t vp = 0;

                    // Pack valid pages: 1 bit per page, 8 pages per byte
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
                                
                // Reset metadata arrays for next batch
                memset(ovp_acc.data(), 0, ovp_acc.size());
                
                // Reset the last byte position
                last_byte_pos = 0;
                // Reset the pages written
                pages_written = 0;
                // Update the total pages written
                total_pages_written += pages_before_flush;
            }

            last_byte_pos += 2*(last_byte_pos%4096 == 0);

            if (total_pages_written == 16384) {
                // Write chunk data for all completed chunks that haven't been written yet
                while (chunks_written < chunk_objects.size()) {
                    const auto& chunk = chunk_objects[chunks_written];
                    
                    // Format: [start_page (64-bit)][end_page (64-bit)][num_separators (32-bit)][compressed_length_varint][compressed_chunk_data]
                    const size_t compressed_size = chunk.compressed_data.size();
                    size_t compressed_length_varint_size = VarintSize(compressed_size);
                    
                    size_t total_chunk_entry_size = 2*sizeof(uint64_t) + 
                                                     sizeof(uint32_t) +
                                                     compressed_length_varint_size + compressed_size;
                    std::vector<uint8_t> chunk_entry;
                    chunk_entry.resize(total_chunk_entry_size);
                    
                    size_t offset = 0;
                    // Write start_page as 64-bit integer (little-endian)
                    uint64_t start_page_le = chunk.start_page_index;
                    std::memcpy(chunk_entry.data() + offset, &start_page_le, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    // Write end_page as 64-bit integer (little-endian)
                    uint64_t end_page_le = chunk.end_page_index;
                    std::memcpy(chunk_entry.data() + offset, &end_page_le, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    // Write num_separators as 32-bit integer (little-endian)
                    uint32_t num_separators_le = chunk.num_separators;
                    std::memcpy(chunk_entry.data() + offset, &num_separators_le, sizeof(uint32_t));
                    offset += sizeof(uint32_t);
                    // Write compressed_length
                    EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, compressed_size);
                    offset += compressed_length_varint_size;
                    // Write compressed_chunk_data
                    std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), compressed_size);
                    
                    // Write to bmeta file
                    ssize_t bytes_written_out = axiom::storage::write(bmeta_fd, chunk_entry.data(), chunk_entry.size());
                    if (bytes_written_out < 0) {
                        error = std::error_code(errno, std::system_category()); // Write to bmeta failed
                        axiom::storage::close(std::exchange(sstable_fd, -1));
                        axiom::storage::close(std::exchange(bmeta_fd, -1));
                        return std::nullopt;
                    }
                    if (static_cast<size_t>(bytes_written_out) != chunk_entry.size()) {
                        error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
                        axiom::storage::close(std::exchange(sstable_fd, -1));
                        axiom::storage::close(std::exchange(bmeta_fd, -1));
                        return std::nullopt;
                    }
                    
                    chunks_written++;
                }
                
                // All queued pages must land before this file is synced+closed.
                const auto drain_t0 = std::chrono::steady_clock::now();
                const int drain_error = page_writer.Drain();
                profile.page_drain_ns += ElapsedNs(drain_t0);
                if (int de = drain_error; de != 0) {
                    error = std::error_code(de, std::system_category());
                    axiom::storage::close(std::exchange(sstable_fd, -1));
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    axiom::storage::close(std::exchange(csmeta_fd, -1));
                    return std::nullopt;
                }
                // sync and close the existing sstable file
                const auto sstable_fsync_t0 = std::chrono::steady_clock::now();
                const int sstable_fsync_result = axiom::storage::fsync(sstable_fd);
                profile.sstable_fsync_ns += ElapsedNs(sstable_fsync_t0);
                if (sstable_fsync_result < 0) {
                    error = std::error_code(errno, std::system_category()); // Sync failed
                    axiom::storage::close(std::exchange(sstable_fd, -1));
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    axiom::storage::close(std::exchange(csmeta_fd, -1));
                    return std::nullopt;
                }
                const auto bmeta_fsync_t0 = std::chrono::steady_clock::now();
                const int bmeta_fsync_result = axiom::storage::fsync(bmeta_fd);
                profile.metadata_fsync_ns += ElapsedNs(bmeta_fsync_t0);
                if (bmeta_fsync_result < 0) {
                    error = std::error_code(errno, std::system_category()); // Sync bmeta failed
                    axiom::storage::close(std::exchange(sstable_fd, -1));
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    axiom::storage::close(std::exchange(csmeta_fd, -1));
                    return std::nullopt;
                }
                flush_segment_hashes();
                const auto trl_segment_t0 = std::chrono::steady_clock::now();
                const bool trl_segment_ok = WriteSstableTrlSegment(
                        trl_map, data_directory, current_sstable_segment_id,
                        zstd_compression_level, error);
                profile.trl_segment_ns += ElapsedNs(trl_segment_t0);
                if (!trl_segment_ok) {
                    axiom::storage::close(std::exchange(sstable_fd, -1));
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    axiom::storage::close(std::exchange(csmeta_fd, -1));
                    return std::nullopt;
                }
                axiom::storage::close(std::exchange(sstable_fd, -1));
                // open a new sstable file
                sstable_id++;
                current_sstable_segment_id = segment_id_for(sstable_id);
                sstable_ids_created.push_back(sstable_id);  // Track new SSTable ID
                ++profile.sstables_emitted;
                std::ostringstream new_sstable_name;
                new_sstable_name << data_directory << "/" << physical_stem << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
                sstable_file_path = new_sstable_name.str();
                sstable_fd = axiom::storage::open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                if (sstable_fd < 0) {
                    error = std::error_code(errno, std::system_category()); // Failed to open new SSTable file
                    axiom::storage::close(std::exchange(bmeta_fd, -1));
                    return std::nullopt;
                }
                // Reset state for new SSTable
                total_pages_written = 0;
                // NOTE: last_key is NOT cleared — the sorted key stream is continuous
                // across sstable rollovers (see compaction.cpp rollover note).
            }
        }
    }

    if (trace_production) {
        const uint64_t production_elapsed = ElapsedNs(production_begin);
        uint64_t production_cpu_end = 0;
        const bool cpu_valid = production_cpu_started &&
            thread_cpu_ns(&production_cpu_end) &&
            production_cpu_end >= production_cpu_begin;
        std::fprintf(stderr,
            "[axiom-flush-produce] subject=%s begin_unix_us=%llu "
            "end_unix_us=%llu elapsed_ns=%llu primary_cpu_valid=%u "
            "primary_cpu_ns=%llu acquire_ns=%llu drain_ns=%llu "
            "sst_sync_ns=%llu metadata_sync_ns=%llu segment_ns=%llu "
            "witness_ns=%llu records=%llu\n",
            bucket_id.c_str(),
            static_cast<unsigned long long>(production_begin_unix_us),
            static_cast<unsigned long long>(production_begin_unix_us +
                                            production_elapsed / 1000),
            static_cast<unsigned long long>(production_elapsed),
            static_cast<unsigned>(cpu_valid),
            static_cast<unsigned long long>(cpu_valid
                ? production_cpu_end - production_cpu_begin : 0),
            static_cast<unsigned long long>(profile.page_acquire_ns - production_acquire_begin),
            static_cast<unsigned long long>(profile.page_drain_ns - production_drain_begin),
            static_cast<unsigned long long>(profile.sstable_fsync_ns - production_sst_sync_begin),
            static_cast<unsigned long long>(profile.metadata_fsync_ns - production_meta_sync_begin),
            static_cast<unsigned long long>(profile.trl_segment_ns - production_segment_begin),
            static_cast<unsigned long long>(profile.route_witness_ns - production_witness_begin),
            static_cast<unsigned long long>(profile.records_emitted));
    }
    flush_trace.Mark("flush.produce");
    // Close the final chunk unconditionally: a chunk exists from its first valid
    // page, and zero accumulated separators is a legitimate single-page chunk.
    // (The old guarded emit dropped a zero-separator final chunk entirely —
    // same defect family as compaction's fold; fence off-by-one read misses.)
    size_t actual_pages = (last_byte_pos + 4095) / 4096;
    if (chunk_valid_pages > 0) {
        if (!close_current_chunk(sstable_id * 16384 + total_pages_written + actual_pages)) {
            error = std::make_error_code(std::errc::invalid_argument);
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            return std::nullopt;
        }
    }
    if (actual_pages > 0) {
        FinalizeRecordPage(output_buffer + (actual_pages - 1) * kRecordPageBytes);
        size_t bytes_to_write = actual_pages * 4096;  // block-aligned: O_DIRECT-safe
        page_writer.Submit(sstable_fd, output_buffer, bytes_to_write);
        output_buffer = nullptr;  // owned by the writer from here
        const auto drain_t0 = std::chrono::steady_clock::now();
        const int drain_error = page_writer.Drain();
        profile.page_drain_ns += ElapsedNs(drain_t0);
        if (int de = drain_error; de != 0) {
            error = std::error_code(de, std::system_category());
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            axiom::storage::close(std::exchange(csmeta_fd, -1));
            return std::nullopt;
        }
        
        // Append opl and ovp accumulators to their respective output vectors
        // Bitpack prefix lengths and valid pages
        // Round up to next multiple of 8 to pack only pages with data
        size_t pages_to_pack = ((actual_pages + 7) / 8) * 8;
        for (size_t i = 0; i < pages_to_pack; i += 8) {
            uint8_t vp = 0;

            // Pack valid pages: 1 bit per page, 8 pages per byte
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
    }
    
    // Write remaining chunk data for all completed chunks that haven't been written yet
    while (chunks_written < chunk_objects.size()) {
        const auto& chunk = chunk_objects[chunks_written];
        
        // Format: [start_page (64-bit)][end_page (64-bit)][num_separators (32-bit)][compressed_length_varint][compressed_chunk_data]
        const size_t compressed_size = chunk.compressed_data.size();
        size_t compressed_length_varint_size = VarintSize(compressed_size);
        
        size_t total_chunk_entry_size = 2*sizeof(uint64_t) + 
                                         sizeof(uint32_t) +
                                         compressed_length_varint_size + compressed_size;
        std::vector<uint8_t> chunk_entry;
        chunk_entry.resize(total_chunk_entry_size);
        
        size_t offset = 0;
        // Write start_page as 64-bit integer (little-endian)
        uint64_t start_page_le = chunk.start_page_index;
        std::memcpy(chunk_entry.data() + offset, &start_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        // Write end_page as 64-bit integer (little-endian)
        uint64_t end_page_le = chunk.end_page_index;
        std::memcpy(chunk_entry.data() + offset, &end_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        // Write num_separators as 32-bit integer (little-endian)
        uint32_t num_separators_le = chunk.num_separators;
        std::memcpy(chunk_entry.data() + offset, &num_separators_le, sizeof(uint32_t));
        offset += sizeof(uint32_t);
        // Write compressed_length
        EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, compressed_size);
        offset += compressed_length_varint_size;
        // Write compressed_chunk_data
        std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), compressed_size);
        
        // Write to bmeta file
        ssize_t bytes_written_out = axiom::storage::write(bmeta_fd, chunk_entry.data(), chunk_entry.size());
        if (bytes_written_out < 0) {
            error = std::error_code(errno, std::system_category()); // Write to bmeta failed
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            return std::nullopt;
        }
        if (static_cast<size_t>(bytes_written_out) != chunk_entry.size()) {
            error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
            axiom::storage::close(std::exchange(sstable_fd, -1));
            axiom::storage::close(std::exchange(bmeta_fd, -1));
            return std::nullopt;
        }
        
        chunks_written++;
    }

    flush_trace.Mark("flush.prepare-route");
    // INDEX REBUILD BEFORE THE DRAIN, so it overlaps the writer flushing its
    // queued pages instead of running with the device idle. PutHashBatch touches
    // only memory; Drain waits on outstanding page writes; the two are
    // independent. Hoisting the insert to once-per-flush cut total cpu but had
    // parked it AFTER this drain, turning many short index stalls into one long
    // one with zero pages in flight -- measured as the flush side of
    // PutHashBatchSection (15.85% of all cpu) running while the device idled.
    // The drain must still precede the SST fsync, but not this in-memory index
    // publication.
    if (trl_map != nullptr && !flush_all_hashes.empty()) {
        const auto route_batch_t0 = std::chrono::steady_clock::now();
        trl_map->PutHashBatch(flush_all_hashes.data(), flush_all_hashes.size(),
                              bucket_id_uint16);
        profile.route_batch_ns += ElapsedNs(route_batch_t0);
        if (verify_flush_routes) {
            for (size_t i = 0; i < flush_all_hashes.size(); ++i) {
                const auto values = trl_map->GetByHash(flush_all_hashes[i]);
                if (std::find(values.begin(), values.end(), bucket_id_uint16) ==
                    values.end()) {
                    std::fprintf(stderr,
                                 "[flush-verify] FATAL route absent after batch "
                                 "bucket=%s index=%llu count=%llu hash=%llu\n",
                                 bucket_id.c_str(),
                                 static_cast<unsigned long long>(i),
                                 static_cast<unsigned long long>(
                                     flush_all_hashes.size()),
                                 static_cast<unsigned long long>(
                                     flush_all_hashes[i]));
                    std::abort();
                }
            }
        }
        flush_all_hashes.clear();
    }
    flush_trace.Mark("flush.route");

    // Unconditional drain before the final sync: the Drain above sits inside
    // "if (actual_pages > 0)", so when the last buffer happens to be empty
    // mid-loop submits could still be in flight here. Nothing may be
    // outstanding when this run is declared durable.
    const auto final_drain_t0 = std::chrono::steady_clock::now();
    const int final_drain_error = page_writer.Drain();
    profile.page_drain_ns += ElapsedNs(final_drain_t0);
    if (int de = final_drain_error; de != 0) {
        error = std::error_code(de, std::system_category());
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }

    const auto final_sstable_fsync_t0 = std::chrono::steady_clock::now();
    const int final_sstable_fsync_result = axiom::storage::fsync(sstable_fd);
    profile.sstable_fsync_ns += ElapsedNs(final_sstable_fsync_t0);
    if (final_sstable_fsync_result < 0) {
        error = std::error_code(errno, std::system_category()); // Final sync failed
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }
    const auto final_bmeta_fsync_t0 = std::chrono::steady_clock::now();
    const int final_bmeta_fsync_result = axiom::storage::fsync(bmeta_fd);
    profile.metadata_fsync_ns += ElapsedNs(final_bmeta_fsync_t0);
    if (final_bmeta_fsync_result < 0) {
        error = std::error_code(errno, std::system_category()); // Final sync bmeta failed
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }
    flush_segment_hashes();
    const auto final_trl_segment_t0 = std::chrono::steady_clock::now();
    const bool final_trl_segment_ok = WriteSstableTrlSegment(
        trl_map, data_directory, current_sstable_segment_id,
        zstd_compression_level, error);
    profile.trl_segment_ns += ElapsedNs(final_trl_segment_t0);
    if (!final_trl_segment_ok) {
        axiom::storage::close(std::exchange(sstable_fd, -1));
        axiom::storage::close(std::exchange(bmeta_fd, -1));
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }
    axiom::storage::close(std::exchange(sstable_fd, -1));
    axiom::storage::close(std::exchange(bmeta_fd, -1));

    // Write inter-chunk separators to csmeta file
    if (!chunk_seps.empty()) {
        // Calculate total size needed for all separators
        size_t total_size = 0;
        for (const auto& sep : chunk_seps) {
            total_size += VarintSize(sep.size()) + sep.size();
        }
        
        // Allocate buffer for serialized separators
        std::vector<uint8_t> csmeta_buffer;
        csmeta_buffer.resize(total_size);
        
        // Serialize all separators into buffer
        size_t offset = 0;
        for (const auto& sep : chunk_seps) {
            size_t varint_size = VarintSize(sep.size());
            EncodeVarint(csmeta_buffer.data() + offset, varint_size, sep.size());
            offset += varint_size;
            // An empty separator's data() may be null; memcpy requires non-null.
            if (sep.size() != 0)
                std::memcpy(csmeta_buffer.data() + offset, sep.data(), sep.size());
            offset += sep.size();
        }
        
        // Write to csmeta file
        ssize_t bytes_written_out = axiom::storage::write(csmeta_fd, csmeta_buffer.data(), csmeta_buffer.size());
        if (bytes_written_out < 0) {
            error = std::error_code(errno, std::system_category()); // Write to csmeta failed
            axiom::storage::close(std::exchange(csmeta_fd, -1));
            return std::nullopt;
        }
        if (static_cast<size_t>(bytes_written_out) != csmeta_buffer.size()) {
            error = std::make_error_code(std::errc::io_error); // Incomplete write to csmeta
            axiom::storage::close(std::exchange(csmeta_fd, -1));
            return std::nullopt;
        }
    }
    
    // Sync csmeta file
    const auto csmeta_fsync_t0 = std::chrono::steady_clock::now();
    const int csmeta_fsync_result = axiom::storage::fsync(csmeta_fd);
    profile.metadata_fsync_ns += ElapsedNs(csmeta_fsync_t0);
    if (csmeta_fsync_result < 0) {
        error = std::error_code(errno, std::system_category()); // Sync csmeta failed
        axiom::storage::close(std::exchange(csmeta_fd, -1));
        return std::nullopt;
    }
    
    axiom::storage::close(std::exchange(csmeta_fd, -1));

    // Construct BucketMetadata object from accumulated data
    BucketMetadata metadata;
    metadata.bucket_id = bucket_id;
    metadata.file_number = file_number;
    metadata.record_format = record_format;
    metadata.page_format = kChecksummedPageFormat;
    metadata.checksum_kind = kXxh3PageChecksum;
    metadata.record_base_seq = record_base_seq;
    metadata.record_max_seq = record_max_seq;
    metadata.has_point_deletions = has_point_deletions;
    metadata.has_multi_versions = has_multi_versions;
    metadata.has_merge_operands = has_merge_operands;
    metadata.point_max_seq = point_max_seq;
    metadata.range_tombstones = std::move(range_tombstones);
    
    // Set bucket number (already extracted earlier)
    metadata.bucket_number = bucket_id_uint16;
    
    metadata.valid_pages_bitmap = std::move(output_valid_pages);
    metadata.sstable_ids = std::move(sstable_ids_created);
    
    // Move chunk entries and inter-chunk separators to metadata
    metadata.chunks = std::move(chunk_objects);
    metadata.chunk_separators = std::move(chunk_seps);
    // The legacy sidecars do not identify the typed record codec or its
    // sequence base. Recovery accepts a legacy bitmap as a commit, so the
    // typed image must be durable BEFORE that bitmap becomes discoverable.
    // Otherwise a crash in between would decode typed SST bytes as legacy.
    if (metadata.page_format != kLegacyPageFormat || record_format != kLegacyRecordFormat || file_number != 0) {
        decltype(flush_all_hashes){}.swap(flush_all_hashes);
        const auto metadata_t0 = std::chrono::steady_clock::now();
        error = metadata.finalize_runmeta_atomic(data_directory);
        profile.metadata_fsync_ns += ElapsedNs(metadata_t0);
        if (error) return std::nullopt;
    }
    const auto bitmap_commit_t0 = std::chrono::steady_clock::now();
    error = PublishFlushBitmap(data_directory, vpmeta_file_path, metadata.valid_pages_bitmap);
    profile.metadata_fsync_ns += ElapsedNs(bitmap_commit_t0);
    if (error) return std::nullopt;
    // The initial SST is emitted even when no rollover occurs.
    ++profile.sstables_emitted;
    profile.success = true;
    flush_trace.Mark("flush.commit");
    
    return metadata;
}

} // namespace axiom

// #include "flush.h"
// #include "varint.h"
// #include <fstream>
// #include <algorithm>
// #include <vector>
// #include <fcntl.h>
// #include <unistd.h>
// #include <cstdlib>
// #include <cstring>
// #include <memory>
// #include <system_error>
// #include <cerrno>
// #include <sstream>
// #include <iomanip>

// // Custom error category for flush operations
// class FlushErrorCategory : public std::error_category {
// public:
//     const char* name() const noexcept override {
//         return "flush";
//     }
    
//     std::string message(int ev) const override {
//         switch (ev) {
//             case 1: return "pages_before_flush cannot be zero";
//             case 2: return "pages_before_flush exceeds SSTable size limit (16384 pages)";
//             case 3: return "pages_before_flush must be a power of 2";
//             case 4: return "pages_before_flush must be divisible by 8 for bitmap alignment";
//             case 5: return "pages_before_flush must divide evenly into 16384 for SSTable boundary alignment";
//             default: return "unknown flush error";
//         }
//     }
// };

// const FlushErrorCategory& flush_error_category() {
//     static FlushErrorCategory category;
//     return category;
// }

// namespace axiom {

// std::optional<BucketMetadata> FlushMemtables(const std::vector<Memtable*>& memtables,
//     const std::string& bucket_id,
//     const std::string& data_directory,
//     size_t pages_before_flush,
//     std::error_code& error) {

//     error.clear(); // Initialize to success

//     if (memtables.empty()) {
//         error = std::make_error_code(std::errc::invalid_argument); // No memtables to flush
//         return std::nullopt;
//     }

//     // Validate that pages_before_flush is a power of 2 and divisible by 8
//     // This ensures it divides evenly into 16384 (SSTable size limit)
//     // Divisible by 8 ensures bitmap packing aligns (8 pages/byte for valid pages, 4 pages/byte for prefix lengths)
//     // Must divide evenly into 16384 so SSTable boundary aligns with buffer flush boundary
//     if (pages_before_flush == 0) {
//         error = std::error_code(1, flush_error_category());
//         return std::nullopt;
//     }
//     if (pages_before_flush > 16384) {
//         error = std::error_code(2, flush_error_category());
//         return std::nullopt;
//     }
//     if ((pages_before_flush & (pages_before_flush - 1)) != 0) {
//         error = std::error_code(3, flush_error_category());
//         return std::nullopt;
//     }
//     if ((pages_before_flush % 8) != 0) {
//         error = std::error_code(4, flush_error_category());
//         return std::nullopt;
//     }
//     if ((16384 % pages_before_flush) != 0) {
//         error = std::error_code(5, flush_error_category());
//         return std::nullopt;
//     }

//     // For memtable flushes, prefix_length is 2
//     const size_t prefix_length = 2;
    
//     // Create full-sized sentinel buffer for continuation pages (6 bytes per page)
//     // Pattern: prefix = 0, diff_depth = 0, differentiator = 0xFF
//     std::vector<uint8_t> sentinel_buffer(6 * pages_before_flush, 0x00);
//     // Fill with sentinel pattern (differentiator = 0xFF for each page)
//     for (size_t i = 0; i < pages_before_flush; ++i) {
//         sentinel_buffer[i * 6 + 5] = 0xFF;  // Set differentiator to 0xFF for each page
//     }
    
//     // Compute filenames based on bucket_id, prepending data_directory
//     const std::string bmeta_file_path = data_directory + "/" + bucket_id + ".bmeta";
//     const std::string vpmeta_file_path = data_directory + "/" + bucket_id + "-" + std::to_string(prefix_length) + ".vpmeta";
//     const std::string plmeta_file_path = data_directory + "/" + bucket_id + ".plmeta";

//     // Type alias for btree iterator
//     using BtreeIterator = absl::btree_map<std::vector<uint8_t>, MemtableEntry>::const_iterator;

//     // Initialize iterators for each memtable's secondary buffer
//     std::vector<BtreeIterator> iterators;
//     std::vector<BtreeIterator> end_iterators;

//     for (const Memtable* memtable : memtables) {
//         const auto& btree = memtable->GetSecondaryBuffer();
//         iterators.push_back(btree.begin());
//         end_iterators.push_back(btree.end());
//     }

//     uint64_t sstable_id = 0;
//     std::ostringstream sstable_name;
//     sstable_name << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
//     std::string sstable_file_path = sstable_name.str();

//     int sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
//     if (sstable_fd < 0) {
//         error = std::error_code(errno, std::system_category()); // Failed to open SSTable file
//         return std::nullopt;
//     }

//     // Open bmeta file for fence entries (append mode)
//     int bmeta_fd = open(bmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
//     if (bmeta_fd < 0) {
//         error = std::error_code(errno, std::system_category()); // Failed to open bmeta file
//         close(sstable_fd);
//         return std::nullopt;
//     }

//     // Allocate aligned buffer for O_DIRECT (requires 4096-byte alignment)
//     const size_t buffer_size = 4096 * pages_before_flush;
//     void* aligned_buffer_raw = nullptr;
//     if (posix_memalign(&aligned_buffer_raw, 4096, buffer_size) != 0) {
//         close(sstable_fd);
//         close(bmeta_fd);
//         error = std::error_code(errno, std::system_category()); // Memory allocation failed
//         return std::nullopt;
//     }
//     uint8_t* output_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
//     std::unique_ptr<uint8_t[], decltype(&free)> output_buffer_guard(output_buffer, &free);
//     // Initialize buffer to zero to avoid writing uninitialized memory
//     std::memset(output_buffer, 0, buffer_size);
//     // End of aligned buffer allocation

//     std::vector<uint8_t> opl_acc(pages_before_flush);
//     std::vector<uint8_t> output_prefix_lengths;
//     std::vector<uint8_t> ovp_acc(pages_before_flush);
//     std::vector<uint8_t> output_valid_pages;
//     std::vector<uint8_t> prefix_acc(6 * pages_before_flush);  // Temporary accumulator for current buffer batch
//     // Initialize prefix_acc with sentinel pattern (continuation pages will keep this, valid pages will overwrite)
//     std::memcpy(prefix_acc.data(), sentinel_buffer.data(), sentinel_buffer.size());
//     std::vector<uint8_t> prefix_info;  // Accumulates across buffer flushes, dumped at SSTable boundaries
//     std::vector<uint8_t> all_fence_pointers;  // Accumulates all fence pointers across all SSTables for BucketMetadata
//     std::vector<uint64_t> sstable_ids_created;  // Track all SSTable IDs created
//     sstable_ids_created.push_back(0);  // Track initial SSTable ID
//     // uint64_t last_byte_pos = 0;
//     uint64_t last_byte_pos = 2;
//     uint64_t pages_written = 0;
//     uint64_t total_pages_written = 0;
//     std::vector<uint8_t> last_prefix(0);
//     std::vector<uint8_t> last_key;

//     std::vector<uint8_t> kv_buf_res;
//     kv_buf_res.reserve(4094);

//     // K-way merge loop
//     while (true) {
//         // Find the minimum key among all current iterator positions
//         // We'll store copies of keys to avoid iterator invalidation issues
//         int min_idx = -1;
//         std::vector<uint8_t> min_key_copy;
        
//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] == end_iterators[i]) {
//                 continue; // Skip exhausted iterators
//             }

//             // Copy the key immediately to avoid accessing invalid memory
//             std::vector<uint8_t> current_key = iterators[i]->first;
            
//             // Validate iterator is still valid before dereferencing
//             if (min_idx == -1) {
//                 min_idx = static_cast<int>(i);
//                 min_key_copy = current_key;
//             } else {
//                 // Lexicographic comparison: find minimum key
//                 if (current_key < min_key_copy) {
//                     min_idx = static_cast<int>(i);
//                     min_key_copy = current_key;
//                 }
//             }
//         }

//         // All iterators exhausted
//         if (min_idx == -1) {
//             break;
//         }

//         // Validate min_idx iterator is still valid
//         if (iterators[min_idx] == end_iterators[min_idx]) {
//             break;
//         }

//         // Use the already-copied minimum key
//         std::vector<uint8_t> min_key = std::move(min_key_copy);

//         // Resolve duplicates: find all iterators with the same key
//         // and select the one with the highest sequence number
//         int winner_idx = min_idx;
//         // Validate iterator before accessing
//         if (iterators[winner_idx] == end_iterators[winner_idx]) {
//             break;
//         }
//         // Copy immediately to avoid accessing invalid memory
//         std::vector<uint8_t> winner_key = iterators[winner_idx]->first;
//         std::vector<uint8_t> winner_value = iterators[winner_idx]->second.value;
//         uint64_t winner_seq = iterators[winner_idx]->second.sequence_number;

//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] == end_iterators[i]) {
//                 continue;
//             }

//             // Copy key immediately to avoid accessing invalid memory
//             std::vector<uint8_t> current_key_copy = iterators[i]->first;
            
//             // Compare using copied key
//             if (current_key_copy == min_key) {
//                 // Same key found - copy sequence number and value immediately, then compare
//                 uint64_t current_seq = iterators[i]->second.sequence_number;
//                 std::vector<uint8_t> current_value = iterators[i]->second.value;
//                 if (current_seq > winner_seq) {
//                     winner_idx = static_cast<int>(i);
//                     winner_seq = current_seq;
//                     winner_key = std::move(current_key_copy);
//                     winner_value = std::move(current_value);
//                 }
//             }
//         }

//         // Validate winner_idx iterator before accessing
//         if (iterators[winner_idx] == end_iterators[winner_idx]) {
//             break;
//         }

//         // Extract the winning key and value (already copied to avoid iterator invalidation issues)
//         std::vector<uint8_t> key = std::move(winner_key);
//         std::vector<uint8_t> value = std::move(winner_value);

//         // Use key and value for page construction
//         size_t key_varint_size = VarintSize(key.size());
//         size_t value_varint_size = VarintSize(value.size());
//         size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
//         std::vector<uint8_t> kv_buf;
//         if (kv_size > 4094) {
//             kv_buf = std::vector<uint8_t>(key_varint_size + value_varint_size + key.size() + value.size());
//         } else {
//             // std::cout << "kv_size: " << kv_size << std::endl;
//             kv_buf_res.resize(kv_size);
//             kv_buf = kv_buf_res;
//         }
//         EncodeVarint(kv_buf.data(), key_varint_size, key.size());
//         std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
//         size_t bytes_after_key = key_varint_size + key.size();
//         EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
//         std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

//         // kv_pairs.push_back(std::make_pair(kv_buf, pages_written + last_byte_pos/4096));
//         std::vector<uint8_t> cur_prefix;
//         cur_prefix.resize(2);
//         size_t actual_bytes_consumed = std::min(key.size(), static_cast<size_t>(2));
//         for (size_t i = 0; i < actual_bytes_consumed; ++i) {
//             cur_prefix[i] = key[i];
//         }
//         if (ovp_acc[pages_written] == 0) {
//             // if first key in page, write offset to page header
//             size_t offset = last_byte_pos%4096;
//             output_buffer[last_byte_pos - offset] = offset >> 8;
//             output_buffer[last_byte_pos - offset + 1] = offset & 0xFF;
//             // set prefix data for page (as appropriate)
//             // std::vector<uint8_t> cur_prefix;
//             // cur_prefix.resize(2);
//             // size_t actual_bytes_consumed = std::min(key.size(), static_cast<size_t>(2));
//             // for (size_t i = 0; i < actual_bytes_consumed; ++i) {
//             //     cur_prefix[i] = key[i];
//             // }
//             opl_acc[pages_written] = actual_bytes_consumed - 1;
//             if (cur_prefix == last_prefix) {
//                 // Find depth at which keys differ
//                 size_t diff_depth = 0;
//                 size_t min_len = std::min(key.size(), last_key.size());
//                 while (diff_depth < min_len && key[diff_depth] == last_key[diff_depth]) {
//                     diff_depth++;
//                 }
//                 // Add page's prefix data to prefix accumulator
//                 // Write 2-byte prefix, 3-byte diff_depth (big-endian), 1-byte differentiator
//                 uint8_t* prefix_ptr = prefix_acc.data() + pages_written * 6;
//                 prefix_ptr[0] = cur_prefix[0];
//                 prefix_ptr[1] = cur_prefix[1];
//                 // Write diff_depth as 3-byte big-endian
//                 prefix_ptr[2] = (diff_depth >> 16) & 0xFF;
//                 prefix_ptr[3] = (diff_depth >> 8) & 0xFF;
//                 prefix_ptr[4] = diff_depth & 0xFF;
//                 // AI Note: No bounds check needed for key[diff_depth]. In lexicographic order, if we
//                 // reach the end of the shorter key (diff_depth == min_len), the current key must be
//                 // longer, so key[diff_depth] is always valid. The reverse (last_key longer) cannot
//                 // occur in sorted order.
//                 // Write differentiator byte (byte at diff_depth in current key)
//                 prefix_ptr[5] = key[diff_depth];
//             } else {
//                 // Different prefix - depth is 0 (no previous page to compare)
//                 // Overwrite sentinel with valid fence pointer (prefix + zero diff_depth + zero differentiator)
//                 uint8_t* prefix_ptr = prefix_acc.data() + pages_written * 6;
//                 prefix_ptr[0] = cur_prefix[0];
//                 prefix_ptr[1] = cur_prefix[1];
//                 // Indices 2-4 (diff_depth) are already zero from sentinel, but index 5 (differentiator) is 0xFF
//                 // Zero it out since this is a valid page with no previous page to compare
//                 prefix_ptr[5] = 0x00;
//             }
//             // last_prefix = cur_prefix;
//         }
//         // set "valid page" flag to 1
//         ovp_acc[pages_written] = 1;
//         last_prefix = cur_prefix;
//         last_key = key;

//         size_t bytes_written = 0;
//         size_t bytes_to_write = kv_buf.size();
//         while (bytes_written < bytes_to_write) {
//             // Calculate bytes to write to the current page
//             size_t rem_in_page = 4096 - (last_byte_pos % 4096);
//             size_t to_copy = std::min(rem_in_page, bytes_to_write - bytes_written);
//             std::memcpy(output_buffer + last_byte_pos, kv_buf.data() + bytes_written, to_copy);
            
//             // Update the bytes to write and the last byte position
//             bytes_written += to_copy;
//             last_byte_pos += to_copy;
            
//             // Update the pages written and the last byte position
//             pages_written += last_byte_pos%4096 == 0;

//             if (pages_written == pages_before_flush) {
//                 // Write the pages to the file
//                 ssize_t bytes_written_out = write(sstable_fd, output_buffer, buffer_size);
//                 if (bytes_written_out < 0) {
//                     error = std::error_code(errno, std::system_category()); // Write failed
//                     close(sstable_fd);
//                     close(bmeta_fd);
//                     return std::nullopt;
//                 }
//                 if (static_cast<size_t>(bytes_written_out) != buffer_size) {
//                     error = std::make_error_code(std::errc::io_error); // Incomplete write
//                     close(sstable_fd);
//                     close(bmeta_fd);
//                     return std::nullopt;
//                 }
//                 memset(output_buffer, 0, buffer_size);

//                 // Bitpack prefix lengths and valid pages
//                 for (size_t i = 0; i < pages_before_flush; i += 8) {
//                     uint8_t pl_v1 = 0;
//                     uint8_t pl_v2 = 0;
//                     uint8_t vp = 0;

//                     // Pack prefix lengths: 2 bits per page, 4 pages per byte
//                     // pl_v1: pages i through i+3
//                     pl_v1 |= ((opl_acc[i] & 0x03) << 0);
//                     pl_v1 |= ((opl_acc[i + 1] & 0x03) << 2);
//                     pl_v1 |= ((opl_acc[i + 2] & 0x03) << 4);
//                     pl_v1 |= ((opl_acc[i + 3] & 0x03) << 6);
//                     // pl_v2: pages i+4 through i+7
//                     pl_v2 |= ((opl_acc[i + 4] & 0x03) << 0);
//                     pl_v2 |= ((opl_acc[i + 5] & 0x03) << 2);
//                     pl_v2 |= ((opl_acc[i + 6] & 0x03) << 4);
//                     pl_v2 |= ((opl_acc[i + 7] & 0x03) << 6);

//                     // Pack valid pages: 1 bit per page, 8 pages per byte
//                     if (ovp_acc[i] != 0) vp |= (1 << 0);
//                     if (ovp_acc[i + 1] != 0) vp |= (1 << 1);
//                     if (ovp_acc[i + 2] != 0) vp |= (1 << 2);
//                     if (ovp_acc[i + 3] != 0) vp |= (1 << 3);
//                     if (ovp_acc[i + 4] != 0) vp |= (1 << 4);
//                     if (ovp_acc[i + 5] != 0) vp |= (1 << 5);
//                     if (ovp_acc[i + 6] != 0) vp |= (1 << 6);
//                     if (ovp_acc[i + 7] != 0) vp |= (1 << 7);

//                     output_prefix_lengths.push_back(pl_v1);
//                     output_prefix_lengths.push_back(pl_v2);
//                     output_valid_pages.push_back(vp);
//                 }
                
//                 // Append prefix accumulator to prefix_info vector (accumulates across buffer flushes)
//                 prefix_info.insert(prefix_info.end(), prefix_acc.begin(), prefix_acc.end());
                
//                 // Reset metadata arrays for next batch
//                 memset(opl_acc.data(), 0, opl_acc.size());
//                 memset(ovp_acc.data(), 0, ovp_acc.size());
//                 // Reset prefix_acc with sentinel pattern (not zeros)
//                 std::memcpy(prefix_acc.data(), sentinel_buffer.data(), sentinel_buffer.size());
                
//                 // Reset the last byte position
//                 last_byte_pos = 0;
//                 // Reset the pages written
//                 pages_written = 0;
//                 // Update the total pages written
//                 total_pages_written += pages_before_flush;
//             }

//             last_byte_pos += 2*(last_byte_pos%4096 == 0);

//             if (total_pages_written == 16384) {
//                 // Write accumulated prefix_info to bmeta file (all fence entries for this SSTable)
//                 if (!prefix_info.empty()) {
//                     ssize_t bytes_written_out = write(bmeta_fd, prefix_info.data(), prefix_info.size());
//                     if (bytes_written_out < 0) {
//                         error = std::error_code(errno, std::system_category()); // Write to bmeta failed
//                         close(sstable_fd);
//                         close(bmeta_fd);
//                         return std::nullopt;
//                     }
//                     if (static_cast<size_t>(bytes_written_out) != prefix_info.size()) {
//                         error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
//                         close(sstable_fd);
//                         close(bmeta_fd);
//                         return std::nullopt;
//                     }
//                     // Accumulate fence pointers for BucketMetadata
//                     all_fence_pointers.insert(all_fence_pointers.end(), prefix_info.begin(), prefix_info.end());
//                     prefix_info.clear(); // Clear for next SSTable
//                 }
                
//                 // sync and close the existing sstable file
//                 if (fsync(sstable_fd) < 0) {
//                     error = std::error_code(errno, std::system_category()); // Sync failed
//                     close(sstable_fd);
//                     close(bmeta_fd);
//                     return std::nullopt;
//                 }
//                 if (fsync(bmeta_fd) < 0) {
//                     error = std::error_code(errno, std::system_category()); // Sync bmeta failed
//                     close(sstable_fd);
//                     close(bmeta_fd);
//                     return std::nullopt;
//                 }
//                 close(sstable_fd);
//                 // open a new sstable file
//                 sstable_id++;
//                 sstable_ids_created.push_back(sstable_id);  // Track new SSTable ID
//                 std::ostringstream new_sstable_name;
//                 new_sstable_name << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
//                 sstable_file_path = new_sstable_name.str();
//                 sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
//                 if (sstable_fd < 0) {
//                     error = std::error_code(errno, std::system_category()); // Failed to open new SSTable file
//                     close(bmeta_fd);
//                     return std::nullopt;
//                 }
//                 // Reset state for new SSTable
//                 total_pages_written = 0;
//                 last_prefix.clear();
//                 last_key.clear();
//             }
//         }

//         // Advance all iterators that had the winning key (skip duplicates)
//         // Use the copied min_key for comparison to avoid accessing invalid memory
//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] == end_iterators[i]) {
//                 continue;
//             }
//             // Copy key immediately to avoid accessing invalid memory
//             std::vector<uint8_t> current_key_copy = iterators[i]->first;
//             if (current_key_copy == min_key) {
//                 ++iterators[i];
//             }
//         }
//     }

//     // Write remaining pages (only the pages actually written)
//     // Calculate actual pages needed based on last_byte_pos, not just pages_written
//     size_t actual_pages = (last_byte_pos + 4095) / 4096;
//     if (actual_pages > 0) {
//         size_t bytes_to_write = actual_pages * 4096;
//         ssize_t bytes_written_out = write(sstable_fd, output_buffer, bytes_to_write);
//         if (bytes_written_out < 0) {
//             error = std::error_code(errno, std::system_category()); // Write failed
//             close(sstable_fd);
//             close(bmeta_fd);
//             return std::nullopt;
//         }
//         if (static_cast<size_t>(bytes_written_out) != bytes_to_write) {
//             error = std::make_error_code(std::errc::io_error); // Incomplete write
//             close(sstable_fd);
//             close(bmeta_fd);
//             return std::nullopt;
//         }

//         // Append final prefix accumulator entries to prefix_info (only actual pages written)
//         prefix_info.insert(prefix_info.end(), prefix_acc.begin(), prefix_acc.begin() + (actual_pages * 6));
        
//         // Append opl and ovp accumulators to their respective output vectors
//         // Bitpack prefix lengths and valid pages
//         // Round up to next multiple of 8 to pack only pages with data
//         size_t pages_to_pack = ((actual_pages + 7) / 8) * 8;
//         for (size_t i = 0; i < pages_to_pack; i += 8) {
//             uint8_t pl_v1 = 0;
//             uint8_t pl_v2 = 0;
//             uint8_t vp = 0;

//             // Pack prefix lengths: 2 bits per page, 4 pages per byte
//             // pl_v1: pages i through i+3
//             pl_v1 |= ((opl_acc[i] & 0x03) << 0);
//             pl_v1 |= ((opl_acc[i + 1] & 0x03) << 2);
//             pl_v1 |= ((opl_acc[i + 2] & 0x03) << 4);
//             pl_v1 |= ((opl_acc[i + 3] & 0x03) << 6);
//             // pl_v2: pages i+4 through i+7
//             pl_v2 |= ((opl_acc[i + 4] & 0x03) << 0);
//             pl_v2 |= ((opl_acc[i + 5] & 0x03) << 2);
//             pl_v2 |= ((opl_acc[i + 6] & 0x03) << 4);
//             pl_v2 |= ((opl_acc[i + 7] & 0x03) << 6);

//             // Pack valid pages: 1 bit per page, 8 pages per byte
//             if (ovp_acc[i] != 0) vp |= (1 << 0);
//             if (ovp_acc[i + 1] != 0) vp |= (1 << 1);
//             if (ovp_acc[i + 2] != 0) vp |= (1 << 2);
//             if (ovp_acc[i + 3] != 0) vp |= (1 << 3);
//             if (ovp_acc[i + 4] != 0) vp |= (1 << 4);
//             if (ovp_acc[i + 5] != 0) vp |= (1 << 5);
//             if (ovp_acc[i + 6] != 0) vp |= (1 << 6);
//             if (ovp_acc[i + 7] != 0) vp |= (1 << 7);

//             output_prefix_lengths.push_back(pl_v1);
//             output_prefix_lengths.push_back(pl_v2);
//             output_valid_pages.push_back(vp);
//         }
//     }
//     // Write final prefix_info to bmeta file (remaining fence entries for final SSTable)
//     if (!prefix_info.empty()) {
//         ssize_t bytes_written_out = write(bmeta_fd, prefix_info.data(), prefix_info.size());
//         if (bytes_written_out < 0) {
//             error = std::error_code(errno, std::system_category()); // Write to bmeta failed
//             close(sstable_fd);
//             close(bmeta_fd);
//             return std::nullopt;
//         }
//         if (static_cast<size_t>(bytes_written_out) != prefix_info.size()) {
//             error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
//             close(sstable_fd);
//             close(bmeta_fd);
//             return std::nullopt;
//         }
//         // Accumulate final fence pointers for BucketMetadata
//         all_fence_pointers.insert(all_fence_pointers.end(), prefix_info.begin(), prefix_info.end());
//     }
    
//     if (fsync(sstable_fd) < 0) {
//         error = std::error_code(errno, std::system_category()); // Final sync failed
//         close(sstable_fd);
//         close(bmeta_fd);
//         return std::nullopt;
//     }
//     if (fsync(bmeta_fd) < 0) {
//         error = std::error_code(errno, std::system_category()); // Final sync bmeta failed
//         close(sstable_fd);
//         close(bmeta_fd);
//         return std::nullopt;
//     }
//     close(sstable_fd);
//     close(bmeta_fd);

//     // Write out metadata files - vpmeta and plmeta
//     int vpmeta_fd = open(vpmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
//     if (vpmeta_fd < 0) {
//         error = std::error_code(errno, std::system_category()); // Failed to open vpmeta file
//         return std::nullopt;
//     }
    
//     int plmeta_fd = open(plmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
//     if (plmeta_fd < 0) {
//         error = std::error_code(errno, std::system_category()); // Failed to open plmeta file
//         close(vpmeta_fd);
//         return std::nullopt;
//     }

//     // Write valid pages bitmap
//     if (!output_valid_pages.empty()) {
//         ssize_t bytes_written_out = write(vpmeta_fd, output_valid_pages.data(), output_valid_pages.size());
//         if (bytes_written_out < 0) {
//             error = std::error_code(errno, std::system_category()); // Write to vpmeta failed
//             close(vpmeta_fd);
//             close(plmeta_fd);
//             return std::nullopt;
//         }
//         if (static_cast<size_t>(bytes_written_out) != output_valid_pages.size()) {
//             error = std::make_error_code(std::errc::io_error); // Incomplete write to vpmeta
//             close(vpmeta_fd);
//             close(plmeta_fd);
//             return std::nullopt;
//         }
//     }

//     // Write prefix lengths bitmap
//     if (!output_prefix_lengths.empty()) {
//         ssize_t bytes_written_out = write(plmeta_fd, output_prefix_lengths.data(), output_prefix_lengths.size());
//         if (bytes_written_out < 0) {
//             error = std::error_code(errno, std::system_category()); // Write to plmeta failed
//             close(vpmeta_fd);
//             close(plmeta_fd);
//             return std::nullopt;
//         }
//         if (static_cast<size_t>(bytes_written_out) != output_prefix_lengths.size()) {
//             error = std::make_error_code(std::errc::io_error); // Incomplete write to plmeta
//             close(vpmeta_fd);
//             close(plmeta_fd);
//             return std::nullopt;
//         }
//     }

//     // Sync both files
//     if (fsync(vpmeta_fd) < 0) {
//         error = std::error_code(errno, std::system_category()); // Sync vpmeta failed
//         close(vpmeta_fd);
//         close(plmeta_fd);
//         return std::nullopt;
//     }
//     if (fsync(plmeta_fd) < 0) {
//         error = std::error_code(errno, std::system_category()); // Sync plmeta failed
//         close(vpmeta_fd);
//         close(plmeta_fd);
//         return std::nullopt;
//     }

//     close(vpmeta_fd);
//     close(plmeta_fd);
    
//     // Construct BucketMetadata object from accumulated data
//     BucketMetadata metadata;
//     metadata.bucket_id = bucket_id;
    
//     // Extract bucket number from bucket_id (e.g., "bucket-5" -> 5)
//     size_t dash_pos = bucket_id.find('-');
//     if (dash_pos != std::string::npos) {
//         try {
//             metadata.bucket_number = std::stoull(bucket_id.substr(dash_pos + 1));
//         } catch (...) {
//             error = std::make_error_code(std::errc::invalid_argument);
//             return std::nullopt;
//         }
//     } else {
//         error = std::make_error_code(std::errc::invalid_argument);
//         return std::nullopt;
//     }
    
//     metadata.prefix_length = prefix_length;
//     metadata.fence_pointers_raw = std::move(all_fence_pointers);
//     metadata.valid_pages_bitmap = std::move(output_valid_pages);
//     metadata.prefix_lengths = std::move(output_prefix_lengths);
//     metadata.sstable_ids = std::move(sstable_ids_created);
    
//     return metadata;
// }

// } // namespace axiom
