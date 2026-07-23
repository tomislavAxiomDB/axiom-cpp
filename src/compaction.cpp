#include "compaction.h"
#include "sorted_run_reader.h"
#include "bucket_metadata.h"
#include "bucket_id_allocator.h"
#include "varint.h"
#include "trl_map.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <system_error>
#include <cerrno>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <zstd.h>

namespace axiom {

namespace {

constexpr size_t kPageSize = 4096;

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
    std::filesystem::remove(sst_path, ec);
    if (sst_path.size() >= 4 && sst_path.compare(sst_path.size() - 4, 4, ".sst") == 0) {
        std::string trl_path = sst_path.substr(0, sst_path.size() - 4) + ".trl";
        std::filesystem::remove(trl_path, ec);
    }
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
    if (!std::filesystem::exists(vpmeta_path, ec)) {
        error = std::make_error_code(std::errc::no_such_file_or_directory);
        return false;
    }
    std::vector<std::pair<uint64_t, std::string>> id_and_path;
    for (const auto& entry : std::filesystem::directory_iterator(data_directory, ec)) {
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
    std::vector<std::string> sst_paths;  // source SSTs for this run
    size_t last_sst_index = 0;           // index into sst_paths of the SST last known to contain the reader position
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    bool has_current = false;
    uint16_t bucket_number = 0;
};

}  // namespace

std::optional<BucketMetadata> CompactRuns(
    const std::string& data_directory,
    const std::vector<std::string>& input_bucket_ids,
    BucketIdAllocator* bucket_id_allocator,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    TRLMap* trl_map,
    std::error_code& error,
    int output_tier,
    const std::function<void(const BucketMetadata&)>& on_output_registered,
    const std::function<void(const std::string&)>& on_output_allocated) {
    error.clear();
    if (input_bucket_ids.empty()) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!bucket_id_allocator) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    if (!ValidateFlushParams(pages_before_flush, error))
        return std::nullopt;

    // Allocate output bucket ID before touching any source runs.
    std::string output_bucket_id = (output_tier >= 0)
        ? bucket_id_allocator->AllocateBucketInTier(static_cast<uint32_t>(output_tier), error)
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

    if (on_output_allocated)
        on_output_allocated(output_bucket_id);

    // Seq range for the compacted run (union of input runs).
    uint64_t min_seq = 0, max_seq = 0;
    bool first = true;
    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        auto range = bucket_id_allocator->GetRunSeqRange(id);
        if (!range) {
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

    // Discover and open one reader per input run
    std::vector<RunCursor> cursors;
    cursors.reserve(input_bucket_ids.size());
    for (const std::string& bucket_id : input_bucket_ids) {
        std::vector<std::string> sst_paths;
        std::string vpmeta_path;
        if (!DiscoverRunPaths(data_directory, bucket_id, sst_paths, vpmeta_path, error))
            return std::nullopt;
        auto reader = std::make_unique<SortedRunReader>();
        if (!reader->Open(sst_paths, vpmeta_path)) {
            error = std::make_error_code(std::errc::io_error);
            return std::nullopt;
        }
        RunCursor cur;
        cur.reader = std::move(reader);
        cur.sst_paths = std::move(sst_paths);
        cur.last_sst_index = cur.reader->GetCurrentSstIndex();
        cur.bucket_number = BucketIdToNumber(bucket_id);
        cur.has_current = cur.reader->Next(cur.key, cur.value);
        cursors.push_back(std::move(cur));
    }

    uint16_t output_bucket_uint16 = BucketIdToNumber(output_bucket_id);
    if (trl_map != nullptr) {
        // Fresh bucket: replenish its lookahead width before any entries are
        // written under it (regeneration; see docs/trlmap_lookahead_registry.md).
        trl_map->NotifyBucketCreated(output_bucket_uint16);
    }
    const std::string bmeta_file_path = data_directory + "/" + output_bucket_id + ".bmeta";
    const std::string vpmeta_file_path = data_directory + "/" + output_bucket_id + ".vpmeta";
    const std::string csmeta_file_path = data_directory + "/" + output_bucket_id + ".csmeta";

    uint64_t sstable_id = 0;
    std::ostringstream sstable_name;
    sstable_name << data_directory << "/" << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    std::string sstable_file_path = sstable_name.str();

    int sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
    if (sstable_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return std::nullopt;
    }
    int bmeta_fd = open(bmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (bmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(sstable_fd);
        return std::nullopt;
    }
    int csmeta_fd = open(csmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (csmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(sstable_fd);
        close(bmeta_fd);
        return std::nullopt;
    }

    const size_t buffer_size = kPageSize * pages_before_flush;
    void* aligned_buffer_raw = nullptr;
    if (posix_memalign(&aligned_buffer_raw, kPageSize, buffer_size) != 0) {
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        return std::nullopt;
    }
    uint8_t* output_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
    std::unique_ptr<uint8_t[], decltype(&free)> output_buffer_guard(output_buffer, &free);
    std::memset(output_buffer, 0, buffer_size);

    std::vector<uint8_t> ovp_acc(pages_before_flush);
    // bmeta chunk entries accumulate in memory and are written ONCE at the
    // end (vpmeta and csmeta already work this way): all three metadata
    // streams become per-partition buffers concatenated at commit, which is
    // the prerequisite for partitioned merges (shared O_APPEND fds would
    // interleave). Durability contract unchanged: the run only exists at
    // RegisterCompactedRun, which follows all metadata fsyncs.
    std::vector<uint8_t> bmeta_buf;
    std::vector<uint8_t> output_valid_pages;
    std::vector<uint8_t> separator_acc;
    uint64_t num_seps = 0;
    std::vector<ChunkEntry> chunk_objects;
    std::vector<std::vector<uint8_t>> chunk_seps;
    uint64_t chunk_start_page = 0;
    uint64_t chunk_valid_pages = 0;  // valid pages in the CURRENT (open) chunk
    std::vector<uint64_t> sstable_ids_created;
    sstable_ids_created.push_back(0);

    uint64_t last_byte_pos = 2;
    uint64_t pages_written = 0;
    uint64_t total_pages_written = 0;
    std::vector<uint8_t> last_key;

    std::string current_sstable_segment_id;
    {
        std::ostringstream oss;
        oss << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
        current_sstable_segment_id = oss.str();
    }

    std::vector<uint8_t> kv_buf_res;
    kv_buf_res.reserve(4094);
    size_t chunks_written = 0;

    // Close the current chunk at end_page (exclusive, global page index).
    // The ONLY way a ChunkEntry is created: called at the 1024th-valid-page
    // boundary and at end-of-run, unconditionally. Zero accumulated separators
    // is a legitimate single-valid-page chunk (its stream compresses to an
    // empty frame). Invariants hold by construction: every chunk emitted
    // exactly once with its final range; inter-chunk separators = chunks - 1.
    auto close_current_chunk = [&](uint64_t end_page) -> bool {
        static const uint8_t kEmpty = 0;
        const void* src = separator_acc.empty() ? static_cast<const void*>(&kEmpty)
                                                : static_cast<const void*>(separator_acc.data());
        size_t max_compressed_size = ZSTD_compressBound(separator_acc.size());
        if (max_compressed_size == 0) return false;
        std::vector<uint8_t> compressed(max_compressed_size);
        size_t compressed_size = ZSTD_compress(compressed.data(), max_compressed_size,
                                               src, separator_acc.size(), zstd_compression_level);
        if (ZSTD_isError(compressed_size)) return false;
        compressed.resize(compressed_size);
        ChunkEntry entry;
        entry.start_page_index = chunk_start_page;
        entry.end_page_index = end_page;
        entry.num_separators = static_cast<uint32_t>(num_seps);
        entry.compressed_size = compressed.size();
        entry.compressed_data = std::move(compressed);
        chunk_objects.push_back(std::move(entry));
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
    while (true) {
        int min_idx = -1;
        for (size_t i = 0; i < cursors.size(); ++i) {
            if (!cursors[i].has_current) continue;
            if (min_idx == -1 || cursors[i].key < cursors[static_cast<size_t>(min_idx)].key)
                min_idx = static_cast<int>(i);
        }
        if (min_idx == -1) break;

        const std::vector<uint8_t>& min_key = cursors[static_cast<size_t>(min_idx)].key;
        // All runs holding this key, in index order; winner = last of them
        // (dedup: second-run-wins / more-recent-wins).
        matched_cursors.clear();
        for (size_t i = 0; i < cursors.size(); ++i) {
            if (!cursors[i].has_current) continue;
            if (static_cast<int>(i) != min_idx && cursors[i].key != min_key) continue;
            matched_cursors.push_back(i);
        }
        const size_t winner_idx = matched_cursors.back();
        const std::vector<uint8_t>& key = cursors[winner_idx].key;
        const std::vector<uint8_t>& value = cursors[winner_idx].value;

        // Deferred route flipping: the merge writes the .trl hash segment only.
        // Routes keep pointing at the (published, readable) INPUT runs for the
        // whole merge, so reads never hold a reference to the unregistered
        // output — the post-registration sweep below flips them. (The old
        // per-key Compact here put the index temporally AHEAD of the data:
        // measured 0.4->2.7 wasted probes/get across one merge as covered keys
        // fell back to recency walks.)
        if (trl_map != nullptr) {
            trl_map->AppendHashToSegment(trl_map->HashOfKey(key.data(), key.size()),
                                         current_sstable_segment_id);
        }

        // From here on: same as flush (page construction, kv_buf, separator/chunk, write)
        size_t key_varint_size = VarintSize(key.size());
        size_t value_varint_size = VarintSize(value.size());
        size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
        // Serialize into the reused buffer directly (resize past the reserve
        // grows its capacity once for the rare oversized record) — the old
        // fresh-vector-then-copy paid an allocation plus a full kv copy per
        // key. (cur_prefix removed: computed, never read.)
        std::vector<uint8_t>& kv_buf = kv_buf_res;
        kv_buf.resize(kv_size);
        EncodeVarint(kv_buf.data(), key_varint_size, key.size());
        std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
        size_t bytes_after_key = key_varint_size + key.size();
        EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
        std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

        if (ovp_acc[pages_written] == 0) {
            size_t offset = last_byte_pos % kPageSize;
            output_buffer[last_byte_pos - offset] = static_cast<uint8_t>(offset >> 8);
            output_buffer[last_byte_pos - offset + 1] = static_cast<uint8_t>(offset & 0xFF);
            if (!last_key.empty()) {
                size_t diff_depth = 0;
                size_t min_len = std::min(key.size(), last_key.size());
                while (diff_depth < min_len && key[diff_depth] == last_key[diff_depth])
                    diff_depth++;
                std::vector<uint8_t> separator(key.begin(), key.begin() + static_cast<ptrdiff_t>(diff_depth + 1));
                if (std::getenv("AXIOM_CHUNK_TRACE") && chunk_valid_pages >= chunk_num_pages) {
                    fprintf(stderr,
                            "[chunk-trace] event: cvp=%llu cnp=%zu global=%llu sst=%llu total=%zu pw=%zu num_seps=%zu\n",
                            (unsigned long long)chunk_valid_pages, chunk_num_pages,
                            (unsigned long long)(sstable_id * 16384 + total_pages_written + pages_written),
                            (unsigned long long)sstable_id, (size_t)total_pages_written, (size_t)pages_written,
                            (size_t)num_seps);
                }
                if (chunk_valid_pages == chunk_num_pages) {
                    // This page begins a NEW chunk; the boundary separator IS the
                    // inter-chunk separator, by definition.
                    if (!close_current_chunk(sstable_id * 16384 + total_pages_written + pages_written)) {
                        error = std::make_error_code(std::errc::invalid_argument);
                        return std::nullopt;
                    }
                    chunk_seps.push_back(std::move(separator));
                    chunk_valid_pages = 0;
                } else {
                    size_t separator_varint_size = VarintSize(separator.size());
                    size_t old_size = separator_acc.size();
                    separator_acc.resize(old_size + separator_varint_size + separator.size());
                    EncodeVarint(separator_acc.data() + old_size, separator_varint_size, separator.size());
                    std::memcpy(separator_acc.data() + old_size + separator_varint_size, separator.data(), separator.size());
                    num_seps++;
                }
            }
            chunk_valid_pages++;
        }
        ovp_acc[pages_written] = 1;
        last_key = key;

        size_t bytes_written = 0;
        size_t bytes_to_write = kv_buf.size();
        while (bytes_written < bytes_to_write) {
            size_t rem_in_page = kPageSize - (last_byte_pos % kPageSize);
            size_t to_copy = std::min(rem_in_page, bytes_to_write - bytes_written);
            std::memcpy(output_buffer + last_byte_pos, kv_buf.data() + bytes_written, to_copy);
            bytes_written += to_copy;
            last_byte_pos += to_copy;
            pages_written += (last_byte_pos % kPageSize == 0) ? 1 : 0;

            if (pages_written == pages_before_flush) {
                ssize_t bytes_written_out = write(sstable_fd, output_buffer, buffer_size);
                if (bytes_written_out < 0) {
                    { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                    return std::nullopt;
                }
                if (static_cast<size_t>(bytes_written_out) != buffer_size) {
                    error = std::make_error_code(std::errc::io_error);
                    return std::nullopt;
                }
                std::memset(output_buffer, 0, buffer_size);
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
                while (chunks_written < chunk_objects.size()) {
                    const ChunkEntry& chunk = chunk_objects[chunks_written];
                    size_t compressed_length_varint_size = VarintSize(chunk.compressed_size);
                    size_t total_chunk_entry_size = 2 * sizeof(uint64_t) + sizeof(uint32_t) +
                        compressed_length_varint_size + chunk.compressed_size;
                    std::vector<uint8_t> chunk_entry(total_chunk_entry_size);
                    size_t offset = 0;
                    uint64_t start_page_le = chunk.start_page_index;
                    std::memcpy(chunk_entry.data() + offset, &start_page_le, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    uint64_t end_page_le = chunk.end_page_index;
                    std::memcpy(chunk_entry.data() + offset, &end_page_le, sizeof(uint64_t));
                    offset += sizeof(uint64_t);
                    uint32_t num_separators_le = chunk.num_separators;
                    std::memcpy(chunk_entry.data() + offset, &num_separators_le, sizeof(uint32_t));
                    offset += sizeof(uint32_t);
                    EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, chunk.compressed_size);
                    offset += compressed_length_varint_size;
                    std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), chunk.compressed_size);
                    bmeta_buf.insert(bmeta_buf.end(), chunk_entry.begin(), chunk_entry.end());
                    chunks_written++;
                }
                if (fsync(sstable_fd) < 0) {
                    { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                    return std::nullopt;
                }
                if (trl_map != nullptr) {
                    std::vector<uint8_t> sstable_trlmap_segment = trl_map->TakeSstableSegment(current_sstable_segment_id);
                    std::vector<uint8_t> to_write;
                    if (!sstable_trlmap_segment.empty()) {
                        size_t max_compressed = ZSTD_compressBound(sstable_trlmap_segment.size());
                        if (max_compressed == 0) {
                            error = std::make_error_code(std::errc::value_too_large);
                            return std::nullopt;
                        }
                        to_write.resize(max_compressed);
                        size_t compressed_size = ZSTD_compress(to_write.data(), max_compressed,
                            sstable_trlmap_segment.data(), sstable_trlmap_segment.size(),
                            zstd_compression_level);
                        if (ZSTD_isError(compressed_size)) {
                            error = std::make_error_code(std::errc::invalid_argument);
                            return std::nullopt;
                        }
                        to_write.resize(compressed_size);
                    }
                    std::string trl_path = data_directory + "/" + current_sstable_segment_id + ".trl";
                    int trl_fd = open(trl_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (trl_fd < 0) {
                        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                        return std::nullopt;
                    }
                    if (!to_write.empty()) {
                        ssize_t nw = write(trl_fd, to_write.data(), to_write.size());
                        if (nw < 0 || static_cast<size_t>(nw) != to_write.size()) {
                            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err trl write, errno=" << e_ << std::endl; error = (nw < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
                            close(trl_fd);
                            return std::nullopt;
                        }
                    }
                    if (fsync(trl_fd) < 0) {
                        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                        close(trl_fd);
                        return std::nullopt;
                    }
                    close(trl_fd);
                }
                close(sstable_fd);
                sstable_id++;
                {
                    std::ostringstream oss;
                    oss << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
                    current_sstable_segment_id = oss.str();
                }
                sstable_ids_created.push_back(sstable_id);
                std::ostringstream new_sstable_name;
                new_sstable_name << data_directory << "/" << output_bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
                sstable_file_path = new_sstable_name.str();
                sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                if (sstable_fd < 0) {
                    { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
                    close(bmeta_fd);
                    close(csmeta_fd);
                    return std::nullopt;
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

        // Advance all readers that had the winning key (recorded by index up
        // front — key comparisons here would race this loop's own overwrites,
        // including through the min_key reference).
        for (size_t mi = 0; mi < matched_cursors.size(); ++mi) {
            const size_t i = matched_cursors[mi];

            bool advanced = cursors[i].reader->Next(cursors[i].key, cursors[i].value);
            cursors[i].has_current = advanced;

            if (!advanced) {
                // Reader exhausted; do not unlink the last SST here to avoid removing the file that
                // may still be referenced by recovery logic. Earlier SSTs have already been unlinked
                // as we advanced through them.
                continue;
            }

            // NOTE: input ssts are NOT unlinked here anymore. Progressive
            // mid-merge unlinking deleted a key's input data before the output
            // was registered — readable NOWHERE for the merge's remaining
            // duration (measured: merge-length read-visibility holes under
            // churn; fallbacks can't help when the files are gone). All input
            // files are deleted at commit, after the output is registered and
            // published — the same ordering the markers and metadata follow.
            // Trade: inputs+output coexist on disk during a merge (standard
            // LSM transient space amplification).
            cursors[i].last_sst_index = cursors[i].reader->GetCurrentSstIndex();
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
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    if (actual_pages > 0) {
        size_t bytes_to_write_final = actual_pages * kPageSize;
        ssize_t n = write(sstable_fd, output_buffer, bytes_to_write_final);
        if (n < 0 || static_cast<size_t>(n) != bytes_to_write_final) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err write, errno=" << e_ << std::endl; error = (n < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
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
    while (chunks_written < chunk_objects.size()) {
        const ChunkEntry& chunk = chunk_objects[chunks_written];
        size_t compressed_length_varint_size = VarintSize(chunk.compressed_size);
        size_t total_chunk_entry_size = 2 * sizeof(uint64_t) + sizeof(uint32_t) +
            compressed_length_varint_size + chunk.compressed_size;
        std::vector<uint8_t> chunk_entry(total_chunk_entry_size);
        size_t offset = 0;
        uint64_t start_page_le = chunk.start_page_index;
        std::memcpy(chunk_entry.data() + offset, &start_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        uint64_t end_page_le = chunk.end_page_index;
        std::memcpy(chunk_entry.data() + offset, &end_page_le, sizeof(uint64_t));
        offset += sizeof(uint64_t);
        uint32_t num_separators_le = chunk.num_separators;
        std::memcpy(chunk_entry.data() + offset, &num_separators_le, sizeof(uint32_t));
        offset += sizeof(uint32_t);
        EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, chunk.compressed_size);
        offset += compressed_length_varint_size;
        std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), chunk.compressed_size);
        bmeta_buf.insert(bmeta_buf.end(), chunk_entry.begin(), chunk_entry.end());
        chunks_written++;
    }
    if (fsync(sstable_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }
    if (trl_map != nullptr) {
        std::vector<uint8_t> sstable_trlmap_segment = trl_map->TakeSstableSegment(current_sstable_segment_id);
        std::vector<uint8_t> to_write;
        if (!sstable_trlmap_segment.empty()) {
            size_t max_compressed = ZSTD_compressBound(sstable_trlmap_segment.size());
            if (max_compressed == 0) {
                error = std::make_error_code(std::errc::value_too_large);
                close(sstable_fd);
                close(bmeta_fd);
                close(csmeta_fd);
                return std::nullopt;
            }
            to_write.resize(max_compressed);
            size_t compressed_size = ZSTD_compress(to_write.data(), max_compressed,
                sstable_trlmap_segment.data(), sstable_trlmap_segment.size(),
                zstd_compression_level);
            if (ZSTD_isError(compressed_size)) {
                error = std::make_error_code(std::errc::invalid_argument);
                close(sstable_fd);
                close(bmeta_fd);
                close(csmeta_fd);
                return std::nullopt;
            }
            to_write.resize(compressed_size);
        }
        std::string trl_path = data_directory + "/" + current_sstable_segment_id + ".trl";
        int trl_fd = open(trl_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (trl_fd < 0) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
        if (!to_write.empty()) {
            ssize_t nw = write(trl_fd, to_write.data(), to_write.size());
            if (nw < 0 || static_cast<size_t>(nw) != to_write.size()) {
                { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err trl write, errno=" << e_ << std::endl; error = (nw < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
                close(trl_fd);
                close(sstable_fd);
                close(bmeta_fd);
                close(csmeta_fd);
                return std::nullopt;
            }
        }
        if (fsync(trl_fd) < 0) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
            close(trl_fd);
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
        close(trl_fd);
    }
    if (!bmeta_buf.empty()) {
        ssize_t bn = write(bmeta_fd, bmeta_buf.data(), bmeta_buf.size());
        if (bn < 0 || static_cast<size_t>(bn) != bmeta_buf.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err bmeta write, errno=" << e_ << std::endl; error = (bn < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(bmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }
    close(sstable_fd);
    close(bmeta_fd);

    int vpmeta_fd = open(vpmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (vpmeta_fd < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(csmeta_fd);
        return std::nullopt;
    }
    if (!output_valid_pages.empty()) {
        ssize_t n = write(vpmeta_fd, output_valid_pages.data(), output_valid_pages.size());
        if (n < 0 || static_cast<size_t>(n) != output_valid_pages.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err write, errno=" << e_ << std::endl; error = (n < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(vpmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(vpmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(vpmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }
    close(vpmeta_fd);

    if (!chunk_seps.empty()) {
        size_t total_size = 0;
        for (const auto& sep : chunk_seps)
            total_size += VarintSize(sep.size()) + sep.size();
        std::vector<uint8_t> csmeta_buffer(total_size);
        size_t offset = 0;
        for (const auto& sep : chunk_seps) {
            size_t varint_size = VarintSize(sep.size());
            EncodeVarint(csmeta_buffer.data() + offset, varint_size, sep.size());
            offset += varint_size;
            std::memcpy(csmeta_buffer.data() + offset, sep.data(), sep.size());
            offset += sep.size();
        }
        ssize_t n = write(csmeta_fd, csmeta_buffer.data(), csmeta_buffer.size());
        if (n < 0 || static_cast<size_t>(n) != csmeta_buffer.size()) {
            { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " short-or-err write, errno=" << e_ << std::endl; error = (n < 0) ? std::error_code(e_, std::system_category()) : std::make_error_code(std::errc::io_error); }
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    if (fsync(csmeta_fd) < 0) {
        { const int e_ = errno; std::cerr << "[compaction-io-fail] compaction.cpp:" << __LINE__ << " errno=" << e_ << std::endl; error = std::error_code(e_, std::system_category()); }
        close(csmeta_fd);
        return std::nullopt;
    }
    close(csmeta_fd);

    BucketMetadata metadata;
    metadata.bucket_id = output_bucket_id;
    metadata.bucket_number = output_bucket_uint16;
    metadata.prefix_length = 2;
    metadata.valid_pages_bitmap = std::move(output_valid_pages);
    metadata.sstable_ids = std::move(sstable_ids_created);
    metadata.chunks = std::move(chunk_objects);
    metadata.chunk_separators = std::move(chunk_seps);

    // Only on success, commit in this order:
    //   1. Register the compacted run and let the caller publish its metadata — a concurrent
    //      reader always sees at least one copy of every key (output-then-inputs may briefly
    //      overlap; both hold the same data and recency picks the output).
    //   2. Delete the input runs' FILES.
    //   3. Free the input IDs (RemoveRun) LAST. Run files are named by bucket ID alone, so an
    //      ID must never re-enter the free pool while files bearing its name still exist: a
    //      concurrent flush could reuse the ID and write fresh files that step 2 would then
    //      clobber (observed as whole flush runs vanishing).
    uint32_t output_id = bucket_id_allocator->ParseBucketId(output_bucket_id);
    if (!bucket_id_allocator->RegisterCompactedRun(output_id, min_seq, max_seq, error))
        return std::nullopt;
    release_guard.committed = true;
    if (on_output_registered)
        on_output_registered(metadata);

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
        const auto sweep_t0 = std::chrono::steady_clock::now();
        std::vector<uint16_t> input_numbers;
        input_numbers.reserve(input_bucket_ids.size());
        for (const std::string& bid : input_bucket_ids)
            input_numbers.push_back(BucketIdToNumber(bid));
        // TWO GLOBAL PASSES, never interleaved per key: removal matching is
        // lookahead-lossy, so a removal can take an la-aliased NEIGHBOR's
        // same-listed-value entry instead of this key's. Per-key flipping
        // left such neighbors route-less until their own flip arrived
        // (measured: 112 real read misses across one 20.7M-key sweep).
        // Inserting EVERY output route first closes the window for every
        // possible victim; pass 2's removals are then harmless regardless of
        // which interchangeable entry they take. Transient: the map holds
        // one merge's extra entries between the passes (bounded, ~1B/key).
        // NB: sstable_ids_created was std::move'd into metadata above —
        // iterate the metadata's list (first sweep shipped reading the
        // moved-from husk: 0 iterations, no routes flipped, gauntlet FAILED).
        uint64_t flipped = 0;
        for (uint64_t sid : metadata.sstable_ids) {
            std::vector<uint64_t> hashes =
                LoadRunTrlHashes(data_directory, output_bucket_id, {sid});
            if (hashes.empty()) {
                std::ostringstream dbg;
                dbg << data_directory << "/" << output_bucket_id << "-" << std::hex
                    << std::setfill('0') << std::setw(4) << sid << ".trl";
                std::error_code dbg_ec;
                const auto sz = std::filesystem::file_size(dbg.str(), dbg_ec);
                std::cerr << "[tiering] sweep EMPTY segment: path=" << dbg.str()
                          << " exists=" << (dbg_ec ? "NO" : "yes")
                          << " size=" << (dbg_ec ? 0 : sz) << std::endl;
            }
            // Dense insert pass: the per-key loop this replaces paid an
            // O(chunk) head-prepend tail shift per hash (InsertFromHash 11.7%
            // + ShiftBitsRight 11.6% in the 50M stall-window profile — a
            // 60-100s chunk-lock storm colliding with flush traffic, and the
            // source of 50M run-to-run variance). PutHashBatch is the flush-
            // proven dense rebuild: one decode-merge-encode per touched chunk,
            // migration redirects handled, no segment append (already on
            // disk). Head-vs-tail run placement is probe-order cosmetics —
            // recency resolution is by bucket seq, not run position.
            trl_map->PutHashBatch(hashes.data(), hashes.size(), output_bucket_uint16);
            flipped += hashes.size();
        }
        const double insert_s = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - sweep_t0).count();
        for (uint64_t sid : metadata.sstable_ids) {
            std::vector<uint64_t> hashes =
                LoadRunTrlHashes(data_directory, output_bucket_id, {sid});
            // Dense grouped removal: one chunk lock + one repack per touched
            // chunk (~170 requests/chunk at segment granularity). The per-hash
            // loop this replaces convoyed against flush-side chunk rebuilds at
            // peak write traffic (305s for one 5.5M-key pass; writers stalled
            // to 6.7k puts/s behind the held-open merge).
            trl_map->RemoveRoutesByHashBatch(hashes.data(), hashes.size(), input_numbers);
        }
        const double sweep_s = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - sweep_t0).count();
        std::cerr << "[tiering] route-flip sweep: " << output_bucket_id << " keys="
                  << flipped << " inputs=" << input_bucket_ids.size()
                  << " insert=" << std::fixed << std::setprecision(2) << insert_s
                  << "s total=" << sweep_s << "s" << std::endl;
    }

    for (size_t j = 0; j < cursors.size(); ++j) {
        const std::string& bucket_id = input_bucket_ids[j];
        // ALL input ssts are deleted here (none are unlinked mid-merge anymore).
        for (size_t s = 0; s < cursors[j].sst_paths.size(); ++s)
            UnlinkSstAndTrl(cursors[j].sst_paths[s]);
        std::error_code ec;
        std::filesystem::remove(data_directory + "/" + bucket_id + ".vpmeta", ec);
        std::filesystem::remove(data_directory + "/" + bucket_id + ".bmeta", ec);
        std::filesystem::remove(data_directory + "/" + bucket_id + ".csmeta", ec);
    }

    for (const std::string& bid : input_bucket_ids) {
        uint32_t id = bucket_id_allocator->ParseBucketId(bid);
        std::error_code rec_ec;
        if (!bucket_id_allocator->RemoveRun(id, rec_ec)) {
            error = rec_ec;
            return std::nullopt;
        }
    }

    return metadata;
}

// First key of an sstable file — the partition-splitter source for
// partitioned merges (docs/partitioned_merges.md): every sstable begins a
// fresh entry at byte 2 of page 0 (the writer opens each file at
// last_byte_pos = 2), so the first key is varint(klen) + bytes from there.
// Reads two pages so a key spanning page 0's payload still parses. Returns
// empty on any error — callers fall back to fewer/no splitters, never to a
// wrong boundary.
std::vector<uint8_t> SstableFirstKey(const std::string& sst_path) {
    std::vector<uint8_t> key;
    const int fd = open(sst_path.c_str(), O_RDONLY);
    if (fd < 0) return key;
    uint8_t raw[2 * kPageSize];
    const ssize_t n = read(fd, raw, sizeof(raw));
    close(fd);
    if (n < static_cast<ssize_t>(kPageSize)) return key;
    // Strip the 2-byte per-page headers into the logical stream.
    std::vector<uint8_t> logical;
    logical.reserve(2 * (kPageSize - 2));
    logical.insert(logical.end(), raw + 2, raw + kPageSize);
    if (n >= static_cast<ssize_t>(2 * kPageSize)) {
        logical.insert(logical.end(), raw + kPageSize + 2, raw + 2 * kPageSize);
    }
    const auto decoded = DecodeVarint(logical.data(), logical.size());
    const uint32_t klen = decoded.first;
    const size_t vbytes = decoded.second;
    if (vbytes == 0 || klen == 0 || vbytes + klen > logical.size()) return key;
    key.assign(logical.begin() + static_cast<long>(vbytes),
               logical.begin() + static_cast<long>(vbytes + klen));
    return key;
}

// Load a run's key hashes from its .trl segment files: sorted, deduplicated.
// Only full-width (64-bit) records participate; unreadable or malformed files
// contribute nothing. Consumer: the harness's entries==disk-KVs invariant.
std::vector<uint64_t> LoadRunTrlHashes(const std::string& data_directory,
                                       const std::string& bucket_id,
                                       const std::vector<uint64_t>& sstable_ids) {
    constexpr size_t kMaxTrlFileSize = 64 * 1024 * 1024;
    std::vector<uint64_t> hashes;
    for (uint64_t sid : sstable_ids) {
        std::ostringstream oss;
        oss << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0')
            << std::setw(4) << sid << ".trl";
        const std::string path = oss.str();
        std::error_code ec;
        auto file_sz = std::filesystem::file_size(path, ec);
        if (ec || file_sz == 0 || file_sz > kMaxTrlFileSize) continue;
        std::ifstream f(path, std::ios::binary);
        if (!f) continue;
        std::vector<uint8_t> compressed(static_cast<size_t>(file_sz));
        f.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(file_sz));
        if (!f) continue;
        unsigned long long orig_size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
        if (orig_size == ZSTD_CONTENTSIZE_ERROR || orig_size == ZSTD_CONTENTSIZE_UNKNOWN) continue;
        if (orig_size > kMaxTrlFileSize) continue;
        std::vector<uint8_t> buf(static_cast<size_t>(orig_size));
        size_t dec = ZSTD_decompress(buf.data(), buf.size(), compressed.data(), compressed.size());
        if (ZSTD_isError(dec) || dec != orig_size) continue;
        size_t off = 0;
        while (off + 1 <= buf.size()) {
            const uint32_t num_bits = static_cast<uint32_t>(buf[off]);
            if (num_bits == 0 || num_bits > 64) break;
            const size_t payload_bytes = (num_bits + 7) / 8;
            if (off + 1 + payload_bytes > buf.size()) break;
            if (num_bits == 64) {
                uint64_t h = 0;
                for (size_t i = 0; i < payload_bytes; ++i) {
                    h |= static_cast<uint64_t>(buf[off + 1 + i]) << (i * 8);
                }
                hashes.push_back(h);
            }
            off += 1 + payload_bytes;
        }
    }
    std::sort(hashes.begin(), hashes.end());
    hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
    return hashes;
}

}  // namespace axiom
