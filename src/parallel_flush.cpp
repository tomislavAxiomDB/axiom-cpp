#include "parallel_flush.h"

#include "flush_range_writer.h"
#include "flush_sort_executor.h"
#include "flush_witness_coordinator.h"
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
    FlushProfileStats& profile, bool& selected, std::error_code& error) {
    selected = false;
    try {
    if (!trl_map || executor.thread_count() < 2 || record_count < 65536)
        return std::nullopt;

    // Fund the extra lane's raw separators, restart codec growth/copy peak,
    // cursors/tree and fixed controls from the deleted 512 KiB hash staging.
    // All arithmetic below is bounded by these conservative early refusals.
    // Max key length was collected in parallel with the original snapshots.
    if (snapshots.size() > 4096 || max_key_length > 65536 ||
        chunk_num_pages == 0 || chunk_num_pages > 65536) return std::nullopt;
    uint64_t leaves = 1;
    while (leaves < snapshots.size()) leaves *= 2;
    const uint64_t c = chunk_num_pages - 1, l = max_key_length;
    const uint64_t restarts = (c + 31) / 32;
    const uint64_t stream = c * (l + 5), payload = c * (l + 11);
    const uint64_t encoded = 20 + 4 * restarts + payload;
    const uint64_t fence_peak = std::max({3 * stream,
        2 * stream + 8 * c + 4 * restarts + 3 * payload,
        2 * stream + 8 * c + 4 * restarts + 2 * payload + encoded,
        2 * stream + 2 * encoded + 24});
    const uint64_t extra_workspace = fence_peak + 65536 +
        96 * snapshots.size() + 32 * leaves + pages_before_flush + 2048 + l;
    if (extra_workspace > 512 * 1024) return std::nullopt;

    // O(shards * log(records/shard)), no extra whole-record pass. A median of
    // the largest snapshot is cheap for hash-sharded memtables; refuse skewed
    // splits rather than funding a second producer with almost no work.
    const auto largest = std::max_element(snapshots.begin(), snapshots.end(),
        [](const auto& a, const auto& b) { return a.size() < b.size(); });
    if (largest == snapshots.end() || largest->empty()) return std::nullopt;
    const MemSpan split = (*largest)[largest->size() / 2].key();
    std::array<std::vector<FlushSnapshotRange>, 2> ranges;
    std::array<size_t, 2> counts{};
    for (auto& range : ranges) range.reserve(snapshots.size());
    for (const auto& snapshot : snapshots) {
        const auto middle = std::lower_bound(snapshot.begin(), snapshot.end(), split,
            [](const MemtableRecord& record, const MemSpan& key) {
                return MemSpanLess(record.key(), key);
            });
        const size_t prefix = static_cast<size_t>(middle - snapshot.begin());
        ranges[0].push_back({0, prefix});
        ranges[1].push_back({prefix, snapshot.size()});
        counts[0] += prefix;
        counts[1] += snapshot.size() - prefix;
    }
    if (std::min(counts[0], counts[1]) < record_count / 4) return std::nullopt;

    // Each alignment pad is strictly shorter than the following encoded
    // record. Payload plus padding is therefore <=2*GetSize; streaming mode
    // needs no such factor. Add each range's possible header-only tail page.
    // IDs name files only; metadata addresses actual output slots.
    const uint64_t multiplier = align_small_records ? 2 : 1;
    if (input_bytes > (UINT64_MAX - 4093) / multiplier) return std::nullopt;
    const uint64_t max_pages = (input_bytes * multiplier + 4093) / 4094 + 2;
    const uint64_t id_block = max_pages / 16384 + 2;
    if (id_block > UINT64_MAX / 2) return std::nullopt;
    // Assembly happens AFTER both producer workspaces disappear. Bound its
    // old/new vector backing overlap separately under the same removed
    // staging allowance; compressed fence payloads are moved/shared, not copied.
    // Deliberately refuse huge tiny-chunk configurations before creating files.
    if (max_pages > (512 * 1024) * 8) return std::nullopt;
    const uint64_t max_chunks = max_pages / chunk_num_pages + 2;
    const uint64_t assembly_workspace = 65536 +
        3 * max_chunks * (sizeof(ChunkEntry) + sizeof(BucketMetadataBytes) + l) +
        3 * ((max_pages + 7) / 8 + 4096) + 6 * id_block * sizeof(uint64_t);
    if (assembly_workspace > 512 * 1024) return std::nullopt;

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

    selected = true;
        FlushHashStorage hashes(record_count);
        detail::FlushWitnessCoordinator witnesses;
        std::array<FlushRangeWriteResult, 2> results;
        std::array<std::error_code, 2> errors;
        std::array<bool, 2> succeeded{};
        std::array<FlushRangeWriteOptions, 2> options;
        for (size_t lane = 0; lane < 2; ++lane) {
            auto& opt = options[lane];
            opt.snapshots = &snapshots;
            opt.ranges = &ranges[lane];
            opt.bucket_id = bucket_id;
            opt.data_directory = data_directory;
            opt.first_sstable_id = lane * id_block;
            opt.sstable_id_limit = (lane + 1) * id_block;
            opt.pages_before_flush = pages_before_flush;
            opt.chunk_num_pages = chunk_num_pages;
            opt.zstd_compression_level = zstd_compression_level;
            opt.align_small_records = align_small_records;
            opt.hashes = hashes.data + (lane == 0 ? 0 : counts[0]);
            opt.hash_capacity = counts[lane];
            opt.persist_witness = [&, lane](const std::string& segment,
                const uint64_t* span, size_t count, std::error_code& ec) {
                if (witnesses.SubmitAndWait(lane, segment, span, count)) return true;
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
        executor.RunCoordinated(2,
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
            });
        for (auto& range : ranges) decltype(ranges)::value_type{}.swap(range);
        uint64_t producer_cpu_ns = 0;
        bool producer_cpu_valid = true;
        for (const auto& result : results) {
            const auto& t = result.telemetry;
            profile.records_emitted += t.records;
            profile.sstables_emitted += result.metadata.sstable_ids.size();
            profile.chunks_emitted += result.metadata.chunks.size();
            profile.page_acquire_ns += t.page_acquire_ns;
            profile.page_drain_ns += t.page_drain_ns;
            profile.fence_encode_ns += t.fence_encode_ns;
            profile.sstable_fsync_ns += t.sstable_fsync_ns;
            producer_cpu_ns += t.primary_cpu_ns;
            producer_cpu_valid &= t.primary_cpu_valid;
        }
        if (!witnesses_ok || !succeeded[0] || !succeeded[1]) {
            if (!error) error = errors[0] ? errors[0] : errors[1];
            if (!error) error = std::make_error_code(std::errc::io_error);
            return std::nullopt;
        }
        if (PhaseTrace::Enabled()) {
            const uint64_t elapsed = Since(produce_begin);
            std::fprintf(stderr,
                "[axiom-flush-ranges] subject=%s begin_unix_us=%llu end_unix_us=%llu "
                "elapsed_ns=%llu producer_cpu_valid=%u producer_cpu_ns=%llu "
                "acquire_ns=%llu drain_ns=%llu witness_wait_ns=%llu records=%llu lanes=2\n",
                bucket_id.c_str(), static_cast<unsigned long long>(produce_unix_us),
                static_cast<unsigned long long>(produce_unix_us + elapsed / 1000),
                static_cast<unsigned long long>(elapsed), producer_cpu_valid ? 1u : 0u,
                static_cast<unsigned long long>(producer_cpu_ns),
                static_cast<unsigned long long>(profile.page_acquire_ns),
                static_cast<unsigned long long>(profile.page_drain_ns),
                static_cast<unsigned long long>(results[0].telemetry.witness_ns +
                    results[1].telemetry.witness_ns),
                static_cast<unsigned long long>(profile.records_emitted));
        }
        trace.Mark("flush.produce");

        // The bitmap/chunks address fixed-size LOGICAL SST slots, not sparse
        // physical file IDs. Move the existing fence payloads; don't rebuild
        // or copy their compressed contents. Nonfinal short SSTs gain invalid
        // bitmap bits, not disk padding. The reader already handles this for
        // independently produced compaction partitions.
        BucketMetadata metadata = std::move(results[0].metadata);
        auto& next = results[1].metadata;
        metadata.bucket_id = bucket_id;
        metadata.bucket_number = bucket_number;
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
        const MemSpan left = results[0].last_key;
        const MemSpan right = results[1].first_key;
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
            metadata.chunks.push_back(std::move(chunk));
        }
        decltype(next.chunks){}.swap(next.chunks);

        const size_t emitted = results[0].hash_count + results[1].hash_count;
        // Only duplicates leave a gap. All witness borrowers have returned;
        // compact once, then retain the existing ONE in-place routing batch.
        if (results[0].hash_count != counts[0])
            std::memmove(hashes.data + results[0].hash_count,
                hashes.data + counts[0], results[1].hash_count * sizeof(uint64_t));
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
        // The shared authoritative writer has a 1 MiB streaming buffer. Both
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
