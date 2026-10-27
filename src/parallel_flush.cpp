#include "parallel_flush.h"

#include "flush_range_writer.h"
#include "flush_sort_executor.h"
#include "flush_witness_coordinator.h"
#include "flush_workspace.h"
#include "phase_trace.h"
#include "run_metadata_io.h"
#include "trl_map.h"
#include "trl_segment_io.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>

namespace axiom {
namespace {

uint64_t Since(std::chrono::steady_clock::time_point begin) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - begin).count();
}

// Reserve the SAME 8N bytes as the serial flush. Default-initialization starts
// uint64_t lifetimes without touching pages for keys later removed by dedup.
// There is no second hash vector and no per-range record/pointer snapshot.
struct FlushHashStorage {
    MmapLargeAllocator<uint64_t> allocator{"axiom-flush-work"};
    uint64_t* data;
    size_t count;
    explicit FlushHashStorage(size_t n) : data(allocator.allocate(n)), count(n) {
        std::uninitialized_default_construct_n(data, count);
    }
    void Reset() { allocator.deallocate(data, count); data = nullptr; }
    ~FlushHashStorage() { Reset(); }
};

}  // namespace

std::optional<BucketMetadata> FlushSortedRanges(
    const std::vector<MemtableSnapshot>& snapshots, size_t record_count,
    uint64_t input_bytes, size_t max_key_length, const std::string& bucket_id,
    const std::string& data_directory, size_t pages_before_flush,
    size_t chunk_num_pages, int zstd_compression_level, TRLMap* trl_map,
    FlushSortExecutor& executor, bool align_small_records, PhaseTrace& trace,
    FlushProfileStats& profile, bool& selected, std::error_code& error,
    size_t reserved_workspace_bytes, uint32_t record_format,
    uint64_t record_base_seq, uint64_t record_max_seq,
    RangeTombstoneImage::Ptr range_tombstones, uint64_t file_number,
    const VersionRetention* retention) {
    selected = false;
    try {
    if (!trl_map || executor.thread_count() < 2 || record_count < 65536)
        return std::nullopt;

    // The source sets reserved their allowance BEFORE admitting records.
    // There is no flush-time budget acquisition or new wait/dependency edge.
    // Standalone callers retain the old staging-only allowance by default.
    if (reserved_workspace_bytes >
        std::numeric_limits<size_t>::max() - kLegacyFlushWorkspaceBytes)
        return std::nullopt;
    const size_t workspace_limit =
        kLegacyFlushWorkspaceBytes + reserved_workspace_bytes;

    // O(lanes * shards * log(records/shard)), no extra whole-record pass. The
    // largest snapshot supplies median/quartile keys; lower_bound puts EVERY
    // copy of an equal key in one lane, retaining global duplicate resolution.
    const auto largest = std::max_element(snapshots.begin(), snapshots.end(),
        [](const auto& a, const auto& b) { return a.size() < b.size(); });
    if (largest == snapshots.end() || largest->empty()) return std::nullopt;

    std::array<std::vector<FlushSnapshotRange>, 4> ranges;
    std::array<size_t, 4> counts{};
    size_t lanes = 0;
    size_t pages_per_lane = pages_before_flush;
    uint64_t id_block = 0;
    uint64_t workspace_required = 0;
    for (size_t candidate : {size_t{4}, size_t{2}}) {
        if (executor.thread_count() < candidate ||
            (candidate == 4 && pages_before_flush < 16))
            continue;
        const auto workspace = EstimateFlushWorkspace(snapshots.size(),
            max_key_length, pages_before_flush, chunk_num_pages, input_bytes,
            align_small_records, candidate);
        if (!workspace) continue;
        workspace_required = workspace->required_bytes;
        if (workspace_required > workspace_limit) continue;
        // Four lanes use HALF-sized buffers, not additional write-buffer
        // capacity: 4*2*(P/2) == 2*2*P pages. The existing validation ensures
        // P/2 remains an eight-page multiple and divides an SST exactly.
        const size_t candidate_pages = candidate == 4
            ? pages_before_flush / 2 : pages_before_flush;

        std::array<MemSpan, 3> split{};
        for (size_t cut = 1; cut < candidate; ++cut) {
            const size_t index = largest->size() / candidate * cut +
                (largest->size() % candidate) * cut / candidate;
            split[cut - 1] = (*largest)[index].key();
        }
        counts.fill(0);
        for (size_t lane = 0; lane < candidate; ++lane)
            ranges[lane].reserve(snapshots.size());
        for (const auto& snapshot : snapshots) {
            auto first = snapshot.begin();
            size_t begin = 0;
            for (size_t lane = 0; lane < candidate; ++lane) {
                const auto last = snapshot.empty() || lane + 1 == candidate ? snapshot.end() :
                    std::lower_bound(first, snapshot.end(), split[lane],
                        [](const MemtableRecord& record, const MemSpan& key) {
                            return MemSpanLess(record.key(), key);
                        });
                const size_t end = snapshot.empty() ? 0 :
                    static_cast<size_t>(last - snapshot.begin());
                ranges[lane].push_back({begin, end});
                counts[lane] += end - begin;
                first = last;
                begin = end;
            }
        }
        const bool balanced = *std::min_element(counts.begin(),
            counts.begin() + candidate) >= record_count / (2 * candidate);
        if (balanced) {
            lanes = candidate;
            pages_per_lane = candidate_pages;
            id_block = workspace->id_block;
            break;
        }
        // No files or hashes exist yet. Release rejected four-lane controls
        // before trying the old two-lane budget, rather than retaining both.
        for (auto& range : ranges) decltype(ranges)::value_type{}.swap(range);
    }
    if (PhaseTrace::Enabled()) {
        std::fprintf(stderr,
            "[axiom-flush-workspace] subject=%s lanes=%zu reserved_bytes=%zu "
            "limit_bytes=%zu required_bytes=%llu input_bytes=%llu\n",
            bucket_id.c_str(), lanes, reserved_workspace_bytes, workspace_limit,
            static_cast<unsigned long long>(workspace_required),
            static_cast<unsigned long long>(input_bytes));
    }
    if (lanes == 0) return std::nullopt;

    uint16_t bucket_number = 0;
    const size_t dash = bucket_id.find('-');
    if (dash == std::string::npos) {
        selected = true;
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    try {
        bucket_number = static_cast<uint16_t>(std::stoull(bucket_id.substr(dash + 1)));
    } catch (...) {
        selected = true;
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }

    // History pointers were funded when records were admitted. Hash storage
    // remains bounded by distinct input keys, not the number of versions. This
    // history-only pointer pass counts each shard's keys within its lane; the
    // writer resolves overlap between shards without another hash array.
    auto hash_counts = counts;
    size_t hash_capacity = record_count;
    if (retention) {
        hash_counts.fill(0);
        hash_capacity = 0;
        for (size_t lane = 0; lane < lanes; ++lane) {
            for (size_t shard = 0; shard < snapshots.size(); ++shard) {
                const auto range = ranges[lane][shard];
                for (size_t i = range.begin; i < range.end; ++i)
                    if (i == range.begin ||
                        !(snapshots[shard][i].key() == snapshots[shard][i - 1].key()))
                        ++hash_counts[lane];
            }
            hash_capacity += hash_counts[lane];
        }
    }
    selected = true;
        FlushHashStorage hashes(hash_capacity);
        detail::FlushWitnessCoordinator witnesses(lanes);
        std::array<FlushRangeWriteResult, 4> results;
        std::array<std::error_code, 4> errors;
        std::array<bool, 4> succeeded{};
        std::array<uint64_t, 4> queue_wait_ns{};
        std::array<FlushRangeWriteOptions, 4> options;
        std::array<size_t, 4> hash_offsets{};
        for (size_t lane = 0; lane < lanes; ++lane) {
            if (lane != 0) hash_offsets[lane] = hash_offsets[lane - 1] + hash_counts[lane - 1];
            auto& opt = options[lane];
            opt.snapshots = &snapshots;
            opt.ranges = &ranges[lane];
            opt.bucket_id = bucket_id;
            opt.file_number = file_number;
            opt.data_directory = data_directory;
            opt.first_sstable_id = lane * id_block;
            opt.sstable_id_limit = (lane + 1) * id_block;
            opt.pages_before_flush = pages_per_lane;
            opt.chunk_num_pages = chunk_num_pages;
            opt.zstd_compression_level = zstd_compression_level;
            opt.align_small_records = align_small_records;
            opt.record_format = record_format;
            opt.record_base_seq = record_base_seq;
            opt.range_tombstones = range_tombstones;
            opt.record_max_seq = record_max_seq;
            opt.retention = retention;
            opt.hashes = hashes.data + hash_offsets[lane];
            opt.hash_capacity = hash_counts[lane];
            opt.persist_witness = [&, lane](const std::string& segment,
                const uint64_t* span, size_t count, std::error_code& ec) {
                if (witnesses.SubmitAndWait(lane, segment, span, count)) return true;
                ec = std::make_error_code(std::errc::operation_canceled);
                return false;
            };
            opt.submit_final_witness = [&, lane](const std::string& segment,
                const uint64_t* span, size_t count, std::error_code& ec) {
                if (witnesses.SubmitFinal(lane, segment, span, count)) return true;
                ec = std::make_error_code(std::errc::operation_canceled);
                return false;
            };
        }
        trace.Mark("flush.prepare");
        const auto produce_begin = std::chrono::steady_clock::now();
        const uint64_t produce_unix_us = std::chrono::duration_cast<
            std::chrono::microseconds>(std::chrono::system_clock::now()
                .time_since_epoch()).count();
        bool witnesses_ok = false;
        executor.RunCoordinated(lanes,
            [&](size_t lane) {
                try {
                    succeeded[lane] = WriteFlushRange(options[lane],
                        &results[lane], errors[lane]);
                    if (!succeeded[lane]) witnesses.Abort();
                } catch (...) {
                    witnesses.Abort();
                    witnesses.ProducerFinished(lane);
                    throw;
                }
                witnesses.ProducerFinished(lane);
            },
            [&] {
                try {
                // Exactly ONE full-SST raw/compressed witness workspace per
                // flush, just as before. No queue copies and no second cache.
                witnesses_ok = witnesses.Run([&](const std::string& segment,
                    const uint64_t* span, size_t count) {
                    const auto append_begin = std::chrono::steady_clock::now();
                    if (trl_map) trl_map->AppendHashesToSegment(span, count, segment);
                    profile.route_witness_ns += Since(append_begin);
                    const auto persist_begin = std::chrono::steady_clock::now();
                    const bool ok = WriteSstableTrlSegment(trl_map, data_directory,
                        segment, zstd_compression_level, error);
                    profile.trl_segment_ns += Since(persist_begin);
                    return ok;
                });
                } catch (...) {
                    // This includes allocation of Run's std::function before
                    // entering its own catch. Published producers must always
                    // be released before the executor joins them.
                    witnesses.Abort();
                    throw;
                }
            }, queue_wait_ns.data());
        for (auto& range : ranges) decltype(ranges)::value_type{}.swap(range);
        uint64_t producer_cpu_ns = 0;
        uint64_t witness_wait_ns = 0;
        uint64_t writer_depth_max = 0;
        uint64_t writer_depth_final_min = UINT64_MAX;
        uint64_t queue_wait_total_ns = 0;
        uint64_t queue_wait_max_ns = 0;
        bool producer_cpu_valid = true;
        bool all_succeeded = witnesses_ok;
        for (size_t lane = 0; lane < lanes; ++lane) {
            const auto& result = results[lane];
            const auto& t = result.telemetry;
            profile.records_emitted += t.records;
            profile.sstables_emitted += result.metadata.sstable_ids.size();
            profile.chunks_emitted += result.metadata.chunks.size();
            profile.page_acquire_ns += t.page_acquire_ns;
            profile.page_drain_ns += t.page_drain_ns;
            profile.fence_encode_ns += t.fence_encode_ns;
            profile.sstable_fsync_ns += t.sstable_fsync_ns;
            producer_cpu_ns += t.primary_cpu_ns;
            witness_wait_ns += t.witness_ns;
            writer_depth_max = std::max(writer_depth_max, t.writer_depth_max);
            writer_depth_final_min = std::min(writer_depth_final_min, t.writer_depth_final);
            queue_wait_total_ns += queue_wait_ns[lane];
            queue_wait_max_ns = std::max(queue_wait_max_ns, queue_wait_ns[lane]);
            producer_cpu_valid &= t.primary_cpu_valid;
            all_succeeded &= succeeded[lane];
            if (!error && errors[lane]) error = errors[lane];
        }
        if (!all_succeeded) {
            if (!error) error = std::make_error_code(std::errc::io_error);
            return std::nullopt;
        }
        if (PhaseTrace::Enabled()) {
            const uint64_t elapsed = Since(produce_begin);
            std::fprintf(stderr,
                "[axiom-flush-ranges] subject=%s begin_unix_us=%llu end_unix_us=%llu "
                "elapsed_ns=%llu producer_cpu_valid=%u producer_cpu_ns=%llu "
                "acquire_ns=%llu drain_ns=%llu witness_wait_ns=%llu records=%llu "
                "lanes=%zu pages_per_lane=%zu writer_depth_max=%llu writer_depth_final_min=%llu "
                "queue_wait_ns=%llu queue_wait_max_ns=%llu\n",
                bucket_id.c_str(), static_cast<unsigned long long>(produce_unix_us),
                static_cast<unsigned long long>(produce_unix_us + elapsed / 1000),
                static_cast<unsigned long long>(elapsed), producer_cpu_valid ? 1u : 0u,
                static_cast<unsigned long long>(producer_cpu_ns),
                static_cast<unsigned long long>(profile.page_acquire_ns),
                static_cast<unsigned long long>(profile.page_drain_ns),
                static_cast<unsigned long long>(witness_wait_ns),
                static_cast<unsigned long long>(profile.records_emitted),
                lanes, pages_per_lane,
                static_cast<unsigned long long>(writer_depth_max),
                static_cast<unsigned long long>(
                    writer_depth_final_min == UINT64_MAX ? 0 : writer_depth_final_min),
                static_cast<unsigned long long>(queue_wait_total_ns),
                static_cast<unsigned long long>(queue_wait_max_ns));
        }
        trace.Mark("flush.produce");

        // The bitmap/chunks address fixed-size LOGICAL SST slots, not sparse
        // physical file IDs. Move the existing fence payloads; don't rebuild
        // or copy their compressed contents. Nonfinal short SSTs gain invalid
        // bitmap bits, not disk padding. The reader already handles this for
        // independently produced compaction partitions.
        BucketMetadata metadata = std::move(results[0].metadata);
        metadata.bucket_id = bucket_id;
        metadata.bucket_number = bucket_number;
        for (size_t lane = 1; lane < lanes; ++lane) {
            auto& next = results[lane].metadata;
            metadata.has_point_deletions |= next.has_point_deletions;
            metadata.has_multi_versions |= next.has_multi_versions;
            metadata.has_merge_operands |= next.has_merge_operands;
            metadata.point_max_seq = std::max(metadata.point_max_seq, next.point_max_seq);
            const uint64_t page_base = metadata.sstable_ids.size() * 16384;
            metadata.valid_pages_bitmap.reserve(page_base / 8 + next.valid_pages_bitmap.size());
            metadata.valid_pages_bitmap.resize(page_base / 8, 0);
            metadata.valid_pages_bitmap.insert(metadata.valid_pages_bitmap.end(),
                next.valid_pages_bitmap.begin(), next.valid_pages_bitmap.end());
            decltype(next.valid_pages_bitmap){}.swap(next.valid_pages_bitmap);
            metadata.sstable_ids.reserve(metadata.sstable_ids.size() + next.sstable_ids.size());
            metadata.sstable_ids.insert(metadata.sstable_ids.end(),
                next.sstable_ids.begin(), next.sstable_ids.end());
            decltype(next.sstable_ids){}.swap(next.sstable_ids);
            const MemSpan left = results[lane - 1].last_key;
            const MemSpan right = results[lane].first_key;
            size_t common = 0;
            while (common < std::min(left.len, right.len) &&
                   left.data[common] == right.data[common]) ++common;
            if (common >= right.len || !MemSpanLess(left, right)) {
                error = std::make_error_code(std::errc::invalid_argument);
                return std::nullopt;
            }
            metadata.chunk_separators.reserve(metadata.chunk_separators.size() +
                1 + next.chunk_separators.size());
            metadata.chunk_separators.emplace_back(right.data, right.data + common + 1);
            for (auto& separator : next.chunk_separators)
                metadata.chunk_separators.push_back(std::move(separator));
            decltype(next.chunk_separators){}.swap(next.chunk_separators);
            metadata.chunks.reserve(metadata.chunks.size() + next.chunks.size());
            for (auto& chunk : next.chunks) {
                chunk.start_page_index += page_base;
                chunk.end_page_index += page_base;
                if (chunk.readable_end_page_index != 0)
                    chunk.readable_end_page_index += page_base;
                metadata.chunks.push_back(std::move(chunk));
            }
            decltype(next.chunks){}.swap(next.chunks);
        }

        size_t emitted = 0;
        // Only duplicates leave a gap. All witness borrowers have returned;
        // compact each occupied span once, then retain ONE in-place routing
        // batch. Forward lane order is safe: each destination ends no later
        // than its original span, and cannot overwrite a later lane's input.
        for (size_t lane = 0; lane < lanes; ++lane) {
            if (emitted != hash_offsets[lane])
                std::memmove(hashes.data + emitted,
                    hashes.data + hash_offsets[lane],
                    results[lane].hash_count * sizeof(uint64_t));
            emitted += results[lane].hash_count;
        }
        trace.Mark("flush.prepare-route");
        if (trl_map && emitted != 0) {
            const auto route_begin = std::chrono::steady_clock::now();
            trl_map->PutHashBatch(hashes.data, emitted, bucket_number);
            profile.route_batch_ns += Since(route_begin);
            const char* verify = std::getenv("AXIOM_VERIFY_FLUSH_ROUTES");
            if (verify && verify[0] == '1') {
                for (size_t i = 0; i < emitted; ++i) {
                    const auto values = trl_map->GetByHash(hashes.data[i]);
                    if (std::find(values.begin(), values.end(), bucket_number) == values.end())
                        std::abort();
                }
            }
        }
        trace.Mark("flush.route");
        // The shared authoritative writer has a 1 MiB streaming buffer. All
        // range writers/workspaces are gone; release 8N hashes as well BEFORE
        // acquiring it. At the minimum N, this and the removed 512 KiB staging
        // alone fund that buffer, without retaining a second run-sized image.
        hashes.Reset();
        // SSTs and witnesses are already durable; pending-flush read fencing,
        // metadata publication and WAL retirement remain the caller's job.
        const auto metadata_begin = std::chrono::steady_clock::now();
        const bool persisted = WriteRunMetaFilesAtomic(data_directory, bucket_id,
            metadata, error);
        profile.metadata_fsync_ns += Since(metadata_begin);
        if (!persisted) return std::nullopt;
        trace.Mark("flush.commit");
        profile.successful_flushes = 1;
        return metadata;
    } catch (const std::bad_alloc&) {
        selected = true;
        error = std::make_error_code(std::errc::not_enough_memory);
    } catch (const std::system_error& failure) {
        selected = true;
        error = failure.code();
    } catch (const std::exception&) {
        selected = true;
        error = std::make_error_code(std::errc::io_error);
    }
    return std::nullopt;
}

}  // namespace axiom
