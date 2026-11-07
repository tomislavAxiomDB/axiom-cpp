#include "flush_range_writer.h"
#include "flush_io_retry.h"
#include "storage_io.h"

#include "async_page_writer.h"
#include "byte_key_order.h"
#include "fence_restart.h"
#include "sep_compress.h"
#include "varint.h"
#include "record_page.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iomanip>
#include <limits>
#include <new>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
namespace {

constexpr uint64_t kPagesPerSstable = 16384;
constexpr size_t kPageBytes = 4096;
// Buffers per lane = outstanding-write cap + one for the producer. Measured
// 2026-09-15: two buffers with one blocking writer left the device at queue
// depth ~2 and 42% idle in every no-merge window of the 5B load. The depth
// actually used adapts inside AsyncPageWriter; this only bounds its memory:
// 17 x 32 KiB = 544 KiB per lane, ~2.1 MiB per four-lane job. Same-binary
// A/B: AXIOM_FLUSH_WRITE_BUFFERS (2 reproduces the old one-outstanding shape).
int RangeWriteBuffers() {
    static const int buffers = [] {
        const char* e = std::getenv("AXIOM_FLUSH_WRITE_BUFFERS");
        const long v = e ? std::strtol(e, nullptr, 10) : 0;
        return static_cast<int>(v >= 2 && v <= 65 ? v : 17);
    }();
    return buffers;
}
using Clock = std::chrono::steady_clock;

uint64_t Elapsed(Clock::time_point start) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start).count());
}

bool ThreadCpuTime(uint64_t* ns) {
    timespec ts{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return false;
    *ns = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
    return true;
}

[[noreturn]] void Fail(std::errc code) {
    throw std::system_error(std::make_error_code(code));
}

struct OwnedFd {
    int value = -1;
    ~OwnedFd() { if (value >= 0) (void)axiom::storage::close(value); }
    void Close() {
        const int closing = value;
        value = -1;
        if (closing >= 0 && axiom::storage::close(closing) != 0)
            FailIoDurability(errno ? errno : EIO, "flush-sst-close");
    }
};

struct Cursor {
    MemtableSnapshot::const_iterator current;
    MemtableSnapshot::const_iterator end;
    uint64_t prefix = 0;
    uint64_t sequence_base = 0;
    void Refresh() {
        if (current == end) { prefix = 0; return; }
        const MemSpan key = current->key();
        prefix = detail::KeyPrefix8(key.data, key.len);
    }
};

template<bool Streaming>
void WriteRange(const FlushRangeWriteOptions& o, FlushRangeWriteResult& result) {
    if ((Streaming ? o.snapshots || o.ranges || o.retention :
         !o.snapshots || !o.ranges || o.snapshots->size() != o.ranges->size()) ||
        o.data_directory.empty() || o.bucket_id.empty() ||
        o.bucket_id.find('/') != std::string::npos ||
        o.pages_before_flush == 0 || o.pages_before_flush > kPagesPerSstable ||
        (o.pages_before_flush & (o.pages_before_flush - 1)) != 0 ||
        o.pages_before_flush % 8 != 0 ||
        kPagesPerSstable % o.pages_before_flush != 0 ||
        o.chunk_num_pages == 0 ||
        o.chunk_num_pages > std::numeric_limits<uint32_t>::max() ||
        o.first_sstable_id >= o.sstable_id_limit ||
        o.sstable_id_limit > std::numeric_limits<uint64_t>::max() / kPagesPerSstable)
        Fail(std::errc::invalid_argument);

    const size_t dash = o.bucket_id.find('-');
    if (dash == std::string::npos || dash + 1 == o.bucket_id.size())
        Fail(std::errc::invalid_argument);
    size_t parsed = 0;
    const uint64_t bucket_number = std::stoull(o.bucket_id.substr(dash + 1), &parsed);
    if (parsed != o.bucket_id.size() - dash - 1 ||
        bucket_number > std::numeric_limits<uint16_t>::max())
        Fail(std::errc::invalid_argument);
    result.metadata.bucket_id = o.bucket_id;
    if (o.file_number == UINT64_MAX) Fail(std::errc::invalid_argument);
    if (o.retention && o.record_format != kTypedRecordFormat) Fail(std::errc::invalid_argument);
    result.metadata.file_number = o.file_number;
    result.metadata.bucket_number = bucket_number;
    result.metadata.record_format = o.record_format;
    result.metadata.page_format = kChecksummedPageFormat;
    result.metadata.checksum_kind = kXxh3PageChecksum;
    result.metadata.record_base_seq = o.record_base_seq;
    result.metadata.record_max_seq = o.record_max_seq;
    result.metadata.point_max_seq = 0;
    result.metadata.range_tombstones = o.range_tombstones;

    // These are O(shards) controls, never a second O(records) snapshot. Each
    // key's bytes and MemtableRecord remain owned by the immutable input arena.
    std::vector<Cursor> cursors;
    const size_t shard_count = Streaming ? 0 : o.snapshots->size();
    cursors.reserve(shard_count);
    bool nonempty = false;
    for (size_t i = 0; i < shard_count; ++i) {
        const auto& snapshot = (*o.snapshots)[i];
        const auto& range = (*o.ranges)[i];
        if (range.begin > range.end || range.end > snapshot.size())
            Fail(std::errc::invalid_argument);
        // Avoid even zero-offset arithmetic on an empty vector's null data.
        if (snapshot.empty()) {
            cursors.push_back({snapshot.end(), snapshot.end(), 0, snapshot.sequence_base});
        } else {
            cursors.push_back({snapshot.begin() + range.begin,
                               snapshot.begin() + range.end, 0, snapshot.sequence_base});
        }
        cursors.back().Refresh();
        nonempty |= range.begin != range.end;
    }
    SortedInputRecord streamed;
    const auto next = [&] {
        std::error_code error;
        const bool have = o.next_record(streamed, error);
        if (error) throw std::system_error(error);
        if (have && ((streamed.key.len && !streamed.key.data) ||
            (streamed.value.len && !streamed.value.data) ||
            streamed.sequence < o.record_base_seq || streamed.sequence > o.record_max_seq ||
            (streamed.type != RecordType::kPut && streamed.type != RecordType::kDelete) ||
            (streamed.type == RecordType::kDelete && streamed.value.len)))
            Fail(std::errc::invalid_argument);
        return have;
    };
    if constexpr (Streaming) nonempty = next();
    if (!nonempty) return;
    if constexpr (!Streaming)
        if (!o.hashes || o.hash_capacity == 0) Fail(std::errc::invalid_argument);
    std::vector<uint64_t> streamed_hashes;

    const size_t missing = cursors.size();
    size_t leaf_base = 1;
    while (leaf_base < cursors.size()) {
        if (leaf_base > std::numeric_limits<size_t>::max() / 2)
            Fail(std::errc::value_too_large);
        leaf_base *= 2;
    }
    if (leaf_base > std::numeric_limits<size_t>::max() / 2)
        Fail(std::errc::value_too_large);
    std::vector<size_t> tree(leaf_base * 2, missing);
    const auto compare_key = [](const Cursor& a, uint64_t prefix, MemSpan key) {
        if (a.prefix != prefix) return a.prefix < prefix ? -1 : 1;
        const MemSpan ak = a.current->key();
        return detail::CompareKeyBytesAfterPrefix(a.prefix, ak.data, ak.len,
                                                 prefix, key.data, key.len);
    };
    const auto winner = [&](size_t a, size_t b) {
        if (a == missing) return b;
        if (b == missing) return a;
        if (cursors[a].prefix != cursors[b].prefix)
            return cursors[a].prefix < cursors[b].prefix ? a : b;
        const int order = compare_key(cursors[a], cursors[b].prefix,
                                      cursors[b].current->key());
        if (order != 0) return order < 0 ? a : b;
        if (o.retention) {
            const uint64_t sa = cursors[a].sequence_base + cursors[a].current->sequence_number();
            const uint64_t sb = cursors[b].sequence_base + cursors[b].current->sequence_number();
            if (sa != sb) return sa > sb ? a : b;
        }
        return std::min(a, b);
    };
    for (size_t i = 0; i < cursors.size(); ++i)
        if (cursors[i].current != cursors[i].end) tree[leaf_base + i] = i;
    for (size_t node = leaf_base; node-- > 1;)
        tree[node] = winner(tree[node * 2], tree[node * 2 + 1]);
    const auto advance = [&](size_t i) {
        ++cursors[i].current;
        cursors[i].Refresh();
        size_t node = leaf_base + i;
        tree[node] = cursors[i].current == cursors[i].end ? missing : i;
        while ((node >>= 1) != 0)
            tree[node] = winner(tree[node * 2], tree[node * 2 + 1]);
    };

    uint64_t sstable_id = o.first_sstable_id;
    const std::string physical_stem = PhysicalRunStem(o.bucket_id, o.file_number);
    std::string segment;
    // Declaration order is load-bearing: on every exception or early exit the
    // writer joins/drains BEFORE this fd guard can close an outstanding fd.
    OwnedFd sstable;
    const auto open_sstable = [&] {
        if (sstable_id >= o.sstable_id_limit) Fail(std::errc::value_too_large);
        std::ostringstream name;
        name << physical_stem << '-' << std::hex << std::setfill('0')
             << std::setw(4) << sstable_id;
        segment = name.str();
        const std::string path = o.data_directory + '/' + segment + ".sst";
        // Reserve before opening: tracking a created file must not allocate.
        // O_EXCL catches an invalid overlapping lane reservation, never
        // truncating another lane's (or an existing authoritative) file.
        if (result.metadata.sstable_ids.size() == result.metadata.sstable_ids.capacity())
            result.metadata.sstable_ids.reserve(result.metadata.sstable_ids.size() + 1);
        sstable.value = detail::OpenFlushFile(path,
            O_WRONLY | O_CREAT | O_EXCL | O_DIRECT, "flush-sst-open");
        result.metadata.sstable_ids.push_back(sstable_id);
    };
    open_sstable();
    const size_t buffer_bytes = kPageBytes * o.pages_before_flush;
    // Two existing buffers per lane (four per logical flush) remain the full
    // allowance. Only the submitted prefix is modified below; reuse restores
    // its zeros after completion and releases idle pages at every SST Drain.
    AsyncPageWriter writer(buffer_bytes, RangeWriteBuffers(),
        IoAccount::kFlushWrite, AsyncPageWriter::RecyclePolicy::kReuseUntilDrain,
        AsyncPageWriter::WriteMode::kDisjointOffsets, nullptr,
        current_io_retry_context, current_io_retry_job,
        storage::MaxTransferBytesForPath(o.data_directory));
    if (writer.alloc_failed()) Fail(std::errc::not_enough_memory);
    auto& profile = result.telemetry;
    const auto acquire = [&] {
        const auto start = Clock::now();
        uint8_t* buffer = writer.Acquire();
        profile.page_acquire_ns += Elapsed(start);
        return buffer;
    };
    uint8_t* output = acquire();
    std::vector<uint8_t> valid(o.pages_before_flush, 0);
    std::vector<uint8_t> separators;
    uint64_t separator_count = 0;
    uint64_t chunk_start = 0;
    uint64_t chunk_valid_pages = 0;
    size_t position = 2;
    size_t pages_in_buffer = 0;
    uint64_t pages_in_sstable = 0;
    size_t sstable_hash_begin = 0;
    bool have_last_key = false;

    const auto local_page = [&] {
        return (sstable_id - o.first_sstable_id) * kPagesPerSstable +
               pages_in_sstable + pages_in_buffer;
    };
    const auto append_valid_pages = [&](size_t pages) {
        const size_t rounded = (pages + 7) / 8 * 8;
        for (size_t p = 0; p < rounded; p += 8) {
            uint8_t byte = 0;
            for (unsigned bit = 0; bit < 8; ++bit)
                byte |= static_cast<uint8_t>((valid[p + bit] != 0) << bit);
            result.metadata.valid_pages_bitmap.push_back(byte);
        }
    };
    const auto close_chunk = [&](uint64_t end_page) {
        std::vector<uint8_t> encoded;
        const auto start = Clock::now();
        const bool built = BuildFenceBlob(separators.data(), separators.size(),
            static_cast<uint32_t>(separator_count), o.zstd_compression_level,
            RestartFenceEnabled(), &encoded);
        profile.fence_encode_ns += Elapsed(start);
        if (!built) Fail(std::errc::invalid_argument);
        ChunkEntry entry;
        entry.start_page_index = chunk_start;
        entry.end_page_index = end_page;
        entry.num_separators = static_cast<uint32_t>(separator_count);
        entry.compressed_data = std::move(encoded);
        result.metadata.chunks.push_back(std::move(entry));
        chunk_start = end_page;
        separators.clear();
        separator_count = 0;
    };
    const auto seal_sstable = [&](bool final) {
        auto start = Clock::now();
        const int drain_error = writer.Drain();
        profile.page_drain_ns += Elapsed(start);
        if (drain_error != 0)
            throw std::system_error(drain_error, std::system_category());
        start = Clock::now();
        detail::SyncUnreplayableFile(sstable.value, "flush-sst-fsync");
        profile.sstable_fsync_ns += Elapsed(start);
        // Only ordinary input has outer-owned hash storage that survives this
        // worker. Streaming hashes are local and must be acknowledged here.
        const bool handoff = !Streaming && final && o.submit_final_witness;
        const auto& witness = handoff ? o.submit_final_witness : o.persist_witness;
        // A close failure must fail the producer before its final descriptor
        // is accepted. The persistence callback needs only the name and hashes.
        if (handoff) sstable.Close();
        if (witness) {
            std::error_code witness_error;
            start = Clock::now();
            const bool persisted = witness(segment,
                Streaming ? streamed_hashes.data() : o.hashes + sstable_hash_begin,
                Streaming ? streamed_hashes.size() : result.hash_count - sstable_hash_begin, witness_error);
            profile.witness_ns += Elapsed(start);
            if (!persisted || witness_error)
                throw std::system_error(witness_error ? witness_error :
                                       std::make_error_code(std::errc::io_error));
        }
        sstable_hash_begin = result.hash_count;
        if constexpr (Streaming) streamed_hashes.clear();
        if (!handoff) sstable.Close();
    };

    const auto produce_begin = Clock::now();
    uint64_t cpu_begin = 0;
    const bool cpu_started = ThreadCpuTime(&cpu_begin);
    const VersionRetention latest_only;
    VersionRetention::Cursor versions(o.retention ? *o.retention : latest_only);
    MemSpan considered_key;
    uint64_t considered_sequence = 0;
    bool have_considered = false;
    bool first_streamed = true;
    for (;;) {
        MemSpan key, value;
        uint64_t sequence = 0;
        RecordType type = RecordType::kPut;
        if constexpr (Streaming) {
            if (!first_streamed) {
                result.owned_last_key.clear();
                if (result.last_key.len) result.owned_last_key.assign(result.last_key.data,
                    result.last_key.data + result.last_key.len);
                result.last_key = {result.owned_last_key.data(), static_cast<uint32_t>(result.owned_last_key.size())};
                if (!next()) break;
                if (detail::CompareKeyBytes(streamed.key.data, streamed.key.len,
                    result.last_key.data, result.last_key.len) <= 0) Fail(std::errc::invalid_argument);
            }
            first_streamed = false;
            key = streamed.key; value = streamed.value; sequence = streamed.sequence; type = streamed.type;
        } else {
        if (tree[1] == missing) break;
        const size_t first = tree[1];
        const MemSpan minimum = cursors[first].current->key();
        const uint64_t prefix = cursors[first].prefix;
        const MemtableRecord* record = &*cursors[first].current;
        sequence = cursors[first].sequence_base + record->sequence_number();
        if (o.retention) {
            advance(first);
            const bool same_key = have_considered && minimum == considered_key;
            if (same_key && sequence == considered_sequence) continue;
            if (same_key && sequence > considered_sequence) Fail(std::errc::invalid_argument);
            if (!same_key) versions.ResetKey();
            considered_key = minimum;
            considered_sequence = sequence;
            have_considered = true;
            if (!versions.Keep(sequence, record->type())) continue;
        } else do {
            const size_t current = tree[1];
            const MemtableRecord* candidate = &*cursors[current].current;
            const uint64_t candidate_sequence = cursors[current].sequence_base +
                candidate->sequence_number();
            if (candidate_sequence > sequence) {
                record = candidate;
                sequence = candidate_sequence;
            }
            advance(current);
        } while (tree[1] != missing && compare_key(cursors[tree[1]], prefix, minimum) == 0);

        key = record->key(); value = record->value(); type = record->type();
        }
        const bool continues_group = have_last_key && key == result.last_key;
        result.metadata.point_max_seq = std::max(result.metadata.point_max_seq, sequence);
        result.metadata.has_multi_versions |= static_cast<uint32_t>(continues_group);
        result.metadata.has_merge_operands |= static_cast<uint32_t>(type == RecordType::kMerge);
        result.metadata.has_point_deletions |= static_cast<uint32_t>(IsDeletion(type));
        EncodedRecordHeader header;
        if (!header.Encode(o.record_format, o.record_base_seq, key.len, value.len,
                           sequence, type))
            Fail(std::errc::value_too_large);
        const auto& key_varint = header.key_length;
        const auto& value_varint = header.metadata;
        const size_t key_varint_bytes = header.key_length_bytes;
        const size_t value_varint_bytes = header.metadata_bytes;

        const auto begin_record = [&] {
            if constexpr (!Streaming)
                if (!continues_group && result.hash_count == o.hash_capacity) Fail(std::errc::no_buffer_space);
            // Padding may itself seal an SST. Assign the witness only now,
            // at the actual record start; continuation pages never reassign it.
            if (!continues_group) {
                const uint64_t hash = XXH3_64bits(key.data, key.len);
                if constexpr (Streaming) streamed_hashes.push_back(hash);
                else o.hashes[result.hash_count] = hash;
                ++result.hash_count;
            }
            ++profile.records;
            if (!have_last_key) {
                result.first_key = key;
                if constexpr (Streaming) {
                    if (key.len) result.owned_first_key.assign(key.data, key.data + key.len);
                    result.first_key = {result.owned_first_key.data(), key.len};
                }
            }
            if (valid[pages_in_buffer] == 0) {
                const size_t offset = position % kPageBytes;
                WriteRecordPageHeader(output + position - offset,
                    static_cast<uint16_t>(offset), continues_group);
                if (have_last_key) {
                    size_t depth = 0;
                    const size_t common = std::min(key.len, result.last_key.len);
                    while (depth < common && key.data[depth] == result.last_key.data[depth]) ++depth;
                    if (depth >= key.len && !continues_group) Fail(std::errc::invalid_argument);
                    const size_t separator_bytes = continues_group ? key.len : depth + 1;
                    if (chunk_valid_pages == o.chunk_num_pages) {
                        close_chunk(local_page());
                        result.metadata.chunk_separators.emplace_back();
                        if (separator_bytes != 0)
                            result.metadata.chunk_separators.back().assign(key.data, key.data + separator_bytes);
                        chunk_valid_pages = 0;
                    } else {
                        const size_t length_bytes = VarintSize(separator_bytes);
                        const size_t old_size = separators.size();
                        if (separator_bytes > std::numeric_limits<size_t>::max() - length_bytes ||
                            old_size > std::numeric_limits<size_t>::max() - length_bytes - separator_bytes)
                            Fail(std::errc::value_too_large);
                        separators.resize(old_size + length_bytes + separator_bytes);
                        EncodeVarint(separators.data() + old_size, length_bytes, separator_bytes);
                        if (separator_bytes != 0)
                            std::memcpy(separators.data() + old_size + length_bytes, key.data, separator_bytes);
                        ++separator_count;
                    }
                }
                ++chunk_valid_pages;
            }
            valid[pages_in_buffer] = 1;
            result.last_key = key;
            have_last_key = true;
        };

        struct Slice { const uint8_t* bytes; size_t size; };
        const uint64_t encoded_size = static_cast<uint64_t>(key_varint_bytes) + key.len +
                                      value_varint_bytes + value.len;
        const size_t offset = position % kPageBytes;
        const size_t remaining = kChecksummedPageEnd - offset;
        const size_t padding = o.align_small_records && encoded_size <= kChecksummedPagePayload &&
            offset > 2 && remaining < encoded_size ? remaining : 0;
        // Most records fit strictly inside their current page. They need no
        // per-slice page/buffer/SST checks: emit the same four pieces directly
        // and advance the position once. Strict inequality is load-bearing:
        // exact page endings retain the original header/rollover path below.
        // begin_record still owns every hash, first-record offset and fence.
        if (padding == 0 && encoded_size < remaining) {
            begin_record();
            uint8_t* destination = output + position;
            if (key_varint_bytes != 0) {
                std::memcpy(destination, key_varint.data(), key_varint_bytes);
                destination += key_varint_bytes;
            }
            if (key.len != 0) {
                std::memcpy(destination, key.data, key.len);
                destination += key.len;
            }
            if (value_varint_bytes != 0) {
                std::memcpy(destination, value_varint.data(), value_varint_bytes);
                destination += value_varint_bytes;
            }
            if (value.len != 0)
                std::memcpy(destination, value.data, value.len);
            position += static_cast<size_t>(encoded_size);
            continue;
        }
        static constexpr std::array<uint8_t, kPageBytes> zeros{};
        const std::array<Slice, 5> slices{{{zeros.data(), padding},
            {key_varint.data(), key_varint_bytes}, {key.data, key.len},
            {value_varint.data(), value_varint_bytes}, {value.data, value.len}}};
        size_t slice_index = 0;
        size_t copied = 0;
        bool begun = false;
        while (slice_index < slices.size()) {
            if (slice_index == 1 && !begun) { begin_record(); begun = true; }
            const Slice& slice = slices[slice_index];
            if (copied == slice.size) { ++slice_index; copied = 0; continue; }
            const size_t count = std::min(kChecksummedPageEnd - position % kPageBytes, slice.size - copied);
            std::memcpy(output + position, slice.bytes + copied, count);
            copied += count;
            position += count;
            if (position % kPageBytes == kChecksummedPageEnd) {
                FinalizeRecordPage(output + position - kChecksummedPageEnd);
                position += kPageBytes - kChecksummedPageEnd;
                ++pages_in_buffer;
            }
            if (pages_in_buffer == o.pages_before_flush) {
                writer.SubmitAt(sstable.value, output, buffer_bytes,
                    static_cast<off_t>(pages_in_sstable * kPageBytes));
                profile.bytes_submitted += buffer_bytes;
                output = acquire();
                append_valid_pages(o.pages_before_flush);
                std::memset(valid.data(), 0, valid.size());
                position = 0;
                pages_in_buffer = 0;
                pages_in_sstable += o.pages_before_flush;
            }
            if (position % kPageBytes == 0) position += 2;
            if (pages_in_sstable == kPagesPerSstable) {
                seal_sstable(false);
                ++sstable_id;
                open_sstable();
                pages_in_sstable = 0;
                // last_key and the current chunk span the SST boundary.
            }
        }
    }

    // Preserve the existing header-only trailing page/SST at an exact boundary.
    const size_t actual_pages = (position + kPageBytes - 1) / kPageBytes;
    if (chunk_valid_pages != 0)
        close_chunk((sstable_id - o.first_sstable_id) * kPagesPerSstable +
                    pages_in_sstable + actual_pages);
    if (actual_pages != 0) {
        FinalizeRecordPage(output + (actual_pages - 1) * kPageBytes);
        const size_t bytes = actual_pages * kPageBytes;
        writer.SubmitAt(sstable.value, output, bytes,
            static_cast<off_t>(pages_in_sstable * kPageBytes));
        profile.bytes_submitted += bytes;
        output = nullptr;
        append_valid_pages(actual_pages);
    }
    seal_sstable(true);
    profile.writer_depth_max = writer.max_depth_seen();
    profile.writer_depth_final = writer.depth_limit();
    profile.produce_ns = Elapsed(produce_begin);
    uint64_t cpu_end = 0;
    profile.primary_cpu_valid = cpu_started && ThreadCpuTime(&cpu_end) && cpu_end >= cpu_begin;
    profile.primary_cpu_ns = profile.primary_cpu_valid ? cpu_end - cpu_begin : 0;
}

}  // namespace

bool WriteFlushRange(const FlushRangeWriteOptions& options,
                     FlushRangeWriteResult* result, std::error_code& error) {
    error.clear();
    if (!result) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    *result = FlushRangeWriteResult{};
    try {
        if (options.next_record) WriteRange<true>(options, *result);
        else WriteRange<false>(options, *result);
        return true;
    } catch (const IoShutdownError&) {
        throw;
    } catch (const std::system_error& failure) {
        error = failure.code();
    } catch (const std::bad_alloc&) {
        error = std::make_error_code(std::errc::not_enough_memory);
    } catch (const std::length_error&) {
        error = std::make_error_code(std::errc::value_too_large);
    } catch (const std::out_of_range&) {
        error = std::make_error_code(std::errc::value_too_large);
    } catch (const std::invalid_argument&) {
        error = std::make_error_code(std::errc::invalid_argument);
    } catch (...) {
        error = std::make_error_code(std::errc::io_error);
    }
    return false;
}

bool StitchFlushRangeLanes(FlushRangeWriteResult* results, size_t lanes,
                           BucketMetadata* stitched, std::error_code& error) {
    if (!results || !stitched || lanes == 0) {
        error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    // The bitmap/chunks address fixed-size LOGICAL SST slots, not sparse
    // physical file IDs. Move the existing fence payloads; don't rebuild
    // or copy their compressed contents. Nonfinal short SSTs gain invalid
    // bitmap bits, not disk padding. The reader already handles this for
    // independently produced compaction partitions.
    BucketMetadata& metadata = *stitched;
    metadata = std::move(results[0].metadata);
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
            return false;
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
    return true;
}

}  // namespace axiom
